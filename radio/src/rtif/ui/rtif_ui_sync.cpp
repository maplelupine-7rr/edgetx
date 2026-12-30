/*
 * Copyright (C) EdgeTX
 *
 * License GPLv2: http://www.gnu.org/licenses/gpl-2.0.html
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 */

// The settings go from the UI to the RT as complete images. Nothing triggers
// that: the UI compares what it has with what the RT has confirmed, and sends
// the difference.

#include <string.h>

#include "edgetx.h"
#include "messaging.h"
#include "os/time.h"
#include "rtif/rtif_owned.h"
#include "rtif/ui/rtif_ui.h"
#include "rtif/ui/rtif_ui_parts.h"

using namespace rtif;

constexpr uint32_t COMPARE_MS = 300;
constexpr uint8_t PUSH_REPEATS = 3;  // after one without an answer
constexpr uint32_t OTHER_MODEL_MS = 1000;

static_assert(sizeof(RtImg::ModelData) <= UiLink::IMAGE_SIZE, "IMAGE_SIZE");
static_assert(sizeof(RtImg::RadioData) <= UiLink::IMAGE_SIZE, "IMAGE_SIZE");

constexpr uint8_t IMAGES = TARGET_MODEL + 1;

// By ImageTarget
static struct {
  bool confirmed;  // the RT has the image with this CRC
  uint32_t confirmedCrc;
  // The RT has changed it since the last push, or this has failed
  bool due;
  // The RT has refused this one, or not answered: not again
  bool blocked;
  uint32_t blockedCrc;
  uint32_t blockedModel;  // 0 for the radio
  char notice[80];        // until the RT has the image of the UI, or empty
  // The RT had a change that the UI did not know. Waits for it.
  bool stale;
  uint16_t staleSeq;
  uint8_t timeouts;
  bool settled;  // see rtifUiSyncSettle()
} images[IMAGES];

// The model that the RT runs
struct RtModel {
  bool known;
  uint32_t id;  // 0: none
  // The RT has refused this model. The next ST_FAST tells whether it runs it
  // with the settings from before, or has no model now.
  bool refused;
  uint32_t refusedId;
};
static RtModel rtModel;
static bool noModel;  // as the last message of the RT tells
static bool flashModel;

static struct {
  bool active;
  uint8_t target;
  uint32_t crc;
  uint32_t modelId;
  uint16_t patchSeq;
  bool settles;  // it has begun after rtifUiSyncSettle()
  // Before the push
  bool wasDue;
  RtModel before;
} push;

// For the comparison and for a patch
static union {
  RtImg::RadioData radio;
  RtImg::ModelData model;
} copy;

static uint8_t patched;  // the files to write, as for storageDirty()
static bool hasSummary;  // of this session of the link
static uint16_t patchSeqSeen;
static uint8_t nextImage;    // of this comparison, IMAGES: it is complete
static uint32_t comparedMs;  // start of the last one
static bool compareNow;
static uint32_t modelMs;  // the RT could run the model of the UI from here on

// The RT knows a model by the name of its file
uint32_t rtifUiModelId()
{
  const char* name = g_eeGeneral.currModelFilename;
  return ~RtImg::crc32Add(~0u, name, strnlen(name, LEN_MODEL_FILENAME));
}

static bool runsModel(uint32_t id) { return rtModel.known && rtModel.id == id; }

bool rtifUiMirrorOpen()
{
  return !rtifUiIsLoading() && !noModel && runsModel(rtifUiModelId());
}

bool rtifUiOtherModel()
{
  return rtModel.known && rtModel.id != rtifUiModelId();
}

bool rtifUiNoModel() { return noModel; }

bool rtifUiFlashModel() { return flashModel; }

// ---- What the RT reports, in its order

void rtifUiSyncReset()
{
  hasSummary = false;
  rtModel = {};
  if (push.active) images[push.target].due = true;
  push.active = false;
  rtifUiOwnedReset();
  rtifUiDropWaiting(true);
}

void rtifUiSyncSummary(const StateSummary& s)
{
  // The RT has lost them, so the push gives them back. Not the pots: the RT has
  // to compare them with the positions in the file.
  if (s.flags & (SUMMARY_NO_MODEL | SUMMARY_FLASH_MODEL) ||
      s.modelId != rtifUiModelId())
    storageSavePersistentValues();
  hasSummary = true;
  noModel = s.flags & SUMMARY_NO_MODEL;
  flashModel = s.flags & SUMMARY_FLASH_MODEL;
  rtifUiOwnedKeepMarks(noModel || flashModel ? 0 : s.modelId);
  rtModel = {true, noModel ? 0 : s.modelId, false, 0};
  patchSeqSeen = s.patchSeq;
  images[TARGET_RADIO].confirmed =
      !(s.flags & (SUMMARY_NO_RADIO | SUMMARY_FLASH_RADIO));
  images[TARGET_RADIO].confirmedCrc = s.radioCrc;
  images[TARGET_MODEL].confirmed =
      !(s.flags & (SUMMARY_NO_MODEL | SUMMARY_FLASH_MODEL));
  images[TARGET_MODEL].confirmedCrc = s.imageCrc;
  for (auto& image : images) {
    image.blocked = image.stale = false;
    image.timeouts = 0;
  }
  modelMs = time_get_ms();
  nextImage = IMAGES;
  compareNow = true;
}

void rtifUiSyncFast(bool hasNoModel)
{
  // It runs one now, but the answer to the push comes later
  if (noModel && !hasNoModel) modelMs = time_get_ms();
  noModel = hasNoModel;
  if (rtModel.refused) rtModel = {true, noModel ? 0 : rtModel.refusedId};
}

static void block(const char* notice, const char* field = "")
{
  auto& image = images[push.target];
  image.blocked = true;
  image.blockedCrc = push.crc;
  image.blockedModel = push.modelId;
  snprintf(image.notice, sizeof(image.notice), "%s%s%s", notice,
           *field ? " " : "", field);
  image.timeouts = 0;
}

void rtifUiSyncAck(const SyncAck& ack)
{
  auto& image = images[push.target];
  const bool isModel = push.target == TARGET_MODEL;
  push.active = false;
  if (isModel && (ack.result == SYNC_OK || ack.result == SYNC_INVALID))
    rtifUiOwnedKeepMarks(push.modelId);
  if (ack.result == SYNC_OK) {
    image.confirmed = true;
    image.confirmedCrc = push.crc;
    image.blocked = image.stale = false;
    image.notice[0] = 0;
    image.timeouts = 0;
    image.settled = push.settles;
    if (isModel) {
      rtModel = {true, push.modelId, false, 0};
      flashModel = false;
    }
    return;
  }
  image.due = true;
  if (ack.result != SYNC_STALE) rtifUiDropWaiting(true);
  switch (ack.result) {
    case SYNC_STALE:
      image.stale = true;
      image.staleSeq = push.patchSeq;
      rtModel = push.before;
      compareNow = true;
      break;
    case SYNC_CRC:
      block(STR_RT_NO_ANSWER);
      rtModel = push.before;
      break;
    case SYNC_INVALID: {
      char field[RtImg::FIELD_NAME_SIZE];
      RtImg::rtImageFieldName(field, isModel, ack.badOffset);
      block(STR_RT_REJECTED, field);
      if (isModel) {
        rtModel.refused = true;
        rtModel.refusedId = push.modelId;
      }
      break;
    }
    default:  // PUSH_TIMEOUT
      if (++image.timeouts > PUSH_REPEATS) block(STR_RT_NO_ANSWER);
      break;
  }
}

static void patchModel(uint16_t offset, const uint8_t* data, uint8_t len)
{
  // The RT reports these in other messages. Here they can be old.
  uint16_t owned[OWNED_COUNT];
  for (int i = 0; i < OWNED_COUNT; i++) owned[i] = readOwned(g_model, i);
  RtImg::copyToRt(copy.model, g_model);
  memcpy((uint8_t*)&copy.model + offset, data, len);
  RtImg::copyFromRt(g_model, copy.model);
  for (int i = 0; i < OWNED_COUNT; i++) writeOwned(g_model, i, owned[i]);
}

void rtifUiSyncPatch(const uint8_t* payload)
{
  EvConfigPatch patch;
  memcpy(&patch, payload, sizeof(patch));
  payload += sizeof(patch);
  patchSeqSeen = patch.patchSeq;
  const size_t size =
      patch.target == TARGET_MODEL ? sizeof(copy.model) : sizeof(copy.radio);
  if (!patch.len || patch.offset + patch.len > size) return;
  auto& image = images[patch.target];
  // Also if it is for another model: the user can return to that one
  image.due = true;
  if (patch.target == TARGET_MODEL) {
    if (patch.modelId != rtifUiModelId()) return;
    patchModel(patch.offset, payload, patch.len);
    patched |= EE_MODEL;
  } else {
    RtImg::copyToRt(copy.radio, g_eeGeneral);
    memcpy((uint8_t*)&copy.radio + patch.offset, payload, patch.len);
    RtImg::copyFromRt(g_eeGeneral, copy.radio);
    patched |= EE_GENERAL;
  }
  image.blocked = false;
}

void rtifUiSyncSensor(const EvSensorCreated& e)
{
  // The patch with the sensor follows. It has no name.
  if (e.modelId == rtifUiModelId())
    sensorSetDefault((TelemetryProtocol)e.protocol, e.idx, e.id, e.subId,
                     e.instance);
}

// Before the next push, which tells the RT that the UI has them
static void storePatches()
{
  if (!patched) return;
  storageDirty(patched);
  patched = 0;
  storageCheck(true);
  Messaging::send(Messaging::REFRESH);
}

// ---- Load of a model

void rtifUiSyncUnload()
{
  rtifUiOwnedReset();
  if (!uiLink.endForOldModel(rtifUiIsForModel)) return;
  // As if it had not existed
  images[push.target].due |= push.wasDue;
  rtModel = push.before;
  push.active = false;
}

void rtifUiSyncLoaded()
{
  images[TARGET_MODEL].timeouts = 0;
  modelMs = time_get_ms();
  nextImage = IMAGES;
  compareNow = true;
}

// ---- Comparison

static bool isConfirmed(uint8_t target, uint32_t crc, uint32_t modelId)
{
  const auto& image = images[target];
  return image.confirmed && image.confirmedCrc == crc && !image.due &&
         (target == TARGET_RADIO || runsModel(modelId));
}

// Returns true if it has started a push
static bool compare(uint8_t target)
{
  uint32_t crc, modelId = 0;
  uint16_t len;
  if (target == TARGET_MODEL) {
    RtImg::copyToRt(copy.model, g_model);
    crc = RtImg::rtImageCrc(copy.model);
    len = sizeof(copy.model);
    modelId = rtifUiModelId();
  } else {
    RtImg::copyToRt(copy.radio, g_eeGeneral);
    crc = RtImg::rtImageCrc(copy.radio);
    len = sizeof(copy.radio);
  }

  auto& image = images[target];
  if (isConfirmed(target, crc, modelId)) {
    image.blocked = image.stale = false;
    image.notice[0] = 0;
    image.timeouts = 0;
    image.settled = true;
    return false;
  }
  if (image.blocked && image.blockedCrc == crc &&
      image.blockedModel == modelId) {
    rtifUiDropWaiting(target == TARGET_MODEL);
    return false;
  }
  if (image.stale && image.staleSeq == patchSeqSeen) return false;

  const SyncBegin begin = {
      0, target, modelId, patchSeqSeen, len, ~RtImg::crc32Add(~0u, &copy, len)};
  if (!uiLink.push(begin, &copy)) return false;
  push = {true, target, crc, modelId, patchSeqSeen, true, image.due, rtModel};
  image.due = image.blocked = false;
  // Until the answer, nobody knows which one it runs
  if (target == TARGET_MODEL && !runsModel(modelId)) rtModel = {};
  return true;
}

// The RT refuses an image with a value that is out of bounds, too, but the
// comparison of the images does not see its correction. False: not complete.
static bool compareOwned()
{
  const bool wasWrong = rtifUiOwnedBanner();
  const bool complete = rtifUiOwnedCompare();
  if (wasWrong && !rtifUiOwnedBanner()) images[TARGET_MODEL].blocked = false;
  return complete;
}

void rtifUiSyncPoll()
{
  storePatches();
  if (rtifUiIsLoading() || !hasSummary) return;
  // Before the push: that ends what the RT knows about its own changes
  if (!rtifUiOwnedPoll() || push.active) return;
  const uint32_t now = time_get_ms();
  if (nextImage == IMAGES) {
    if (!compareNow && !rtifUiWaitsForSettings() &&
        now - comparedMs < COMPARE_MS)
      return;
    if (!compareOwned()) return;
    compareNow = false;
    comparedMs = now;
    nextImage = TARGET_RADIO;
  }
  // The model follows as soon as the push of the radio settings has ended
  while (nextImage < IMAGES)
    if (compare(nextImage++)) return;
}

void rtifUiSyncSettle()
{
  for (auto& image : images) image.settled = false;
  push.settles = false;
}

bool rtifUiSyncSettled()
{
  return images[TARGET_RADIO].settled && images[TARGET_MODEL].settled;
}

bool rtifUiSyncModelBlocked()
{
  const auto& model = images[TARGET_MODEL];
  return model.blocked && model.blockedModel == rtifUiModelId();
}

// ---- What the user sees

const char* rtifUiSyncBanner()
{
  const auto& model = images[TARGET_MODEL];
  if (model.notice[0] && model.blockedModel == rtifUiModelId())
    return model.notice;
  if (rtifUiOwnedBanner()) return rtifUiOwnedBanner();
  const auto& radio = images[TARGET_RADIO];
  return radio.notice[0] ? radio.notice : nullptr;
}

const char* rtifUiModelBanner()
{
  if (noModel) return STR_RT_NO_MODEL;
  if (!hasSummary || rtifUiIsLoading() || rtifUiMirrorOpen() ||
      time_get_ms() - modelMs < OTHER_MODEL_MS)
    return nullptr;
  return STR_RT_PREVIOUS_MODEL;
}

void rtifUiSyncStart()
{
  memset(images, 0, sizeof(images));
  rtModel = {};
  push = {};
  noModel = flashModel = hasSummary = compareNow = false;
  patched = 0;
  nextImage = IMAGES;
  rtifUiOwnedStart();
}
