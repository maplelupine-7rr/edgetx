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

#pragma once

// What the files of this directory need from each other, all in the main loop

#include "rtif/ui/rtif_ui_link.h"

// ---- rtif_ui_requests.cpp

// False for a command that is right whatever model the RT runs
bool rtifUiIsForModel(const uint8_t* cmd);
void rtifUiForgetRequests();  // at the load of a model
// A restart of a module or a bind waits until the RT has all settings
bool rtifUiWaitsForSettings();
// The RT does not take the settings that these need, all: also not the model
void rtifUiDropWaiting(bool all);
void rtifUiEndRequest(const rtif::UiLink::Result& result);
// After all messages of the RT
void rtifUiEvalRequests();
// The state as the RT reports it, which can be older than a request
void rtifUiMirrorModuleMode(uint8_t module, uint8_t mode);
void rtifUiMirrorDiscovery(bool on);
// Tells the user that a request has failed, nullptr: nothing to tell
const char* rtifUiNotice();

// A text at the place of the banner for a moment. It has to stay valid.
void rtifUiShowNotice(const char* text);

// ---- rtif_ui_lua.cpp

void rtifUiLuaUnload();  // at the load of a model

// ---- rtif_ui_sync.cpp

void rtifUiSyncStart();
void rtifUiSyncUnload();  // around the load of a model
void rtifUiSyncLoaded();
// The RT runs the model of the UI, so its state belongs to it
bool rtifUiMirrorOpen();
bool rtifUiOtherModel();  // it certainly runs another one
bool rtifUiNoModel();     // it reports that it has none
// The RT has the model from its flash. Until it has that of the UI, its
// persistent values are old.
bool rtifUiFlashModel();
uint32_t rtifUiModelId();  // of the model of the UI
// What has arrived, in its order
void rtifUiSyncReset();
void rtifUiSyncSummary(const rtif::StateSummary& summary);
void rtifUiSyncFast(bool noModel);
void rtifUiSyncAck(const rtif::SyncAck& ack);
void rtifUiSyncPatch(const uint8_t* payload);  // of an EV_CONFIG_PATCH
void rtifUiSyncSensor(const rtif::EvSensorCreated& e);
// After all messages of the RT: sends what the RT does not have
void rtifUiSyncPoll();
// Settled: the RT has confirmed both images as they were at the last call of
// rtifUiSyncSettle(), or later ones
void rtifUiSyncSettle();
bool rtifUiSyncSettled();
bool rtifUiSyncModelBlocked();  // it has refused the present model
// What the RT does not take, and that it runs no model or another one, nullptr:
// nothing to tell
const char* rtifUiSyncBanner();
const char* rtifUiModelBanner();

// ---- rtif_ui_owned.cpp

void rtifUiOwnedStart();
// At a load or a link reset: the RT has to report all values again
void rtifUiOwnedReset();
// The RT no longer has the values that it has reported for other models
void rtifUiOwnedKeepMarks(uint32_t modelId);
void rtifUiOwnedEvent(const uint8_t* payload);  // of an EV_OWNED
void rtifUiOwnedDump(const uint8_t* payload);   // of an OWNED_DUMP
// Asks for all values as soon as the RT runs the model of the UI. False: they
// have not arrived yet, so the UI must not send a value or an image.
bool rtifUiOwnedPoll();
// Sends the values that differ. False: no place for all of them now.
bool rtifUiOwnedCompare();
const char* rtifUiOwnedBanner();  // a value that the RT would not take

// ---- rtif_ui_warnings.cpp

void rtifUiClearWarnings();  // at the load of a model
// Whether RF is on, and why not
void rtifUiMirrorRf(bool pulses, uint8_t holds);
const char* rtifUiRfBanner();
// Opens the dialogs for new startup holds and returns when they are closed.
// Meanwhile the main loop polls the link.
void rtifUiShowWarnings();
