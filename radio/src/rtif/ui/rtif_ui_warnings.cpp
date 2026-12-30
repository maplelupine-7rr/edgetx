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

// The warnings for throttle, switches and pots. The RT evaluates them and keeps
// RF off. The UI shows the dialogs of an unsplit radio and why RF is off.

#include "edgetx.h"
#include "os/time.h"
#include "rtif/ui/rtif_ui.h"
#include "rtif/ui/rtif_ui_parts.h"

using namespace rtif;

constexpr uint32_t UNKNOWN_REASON_MS = 1000;

// The one for a script has no dialog: that would keep the script from running
constexpr uint8_t DIALOG_HOLDS = HOLD_THROTTLE | HOLD_SWITCHES | HOLD_POTS;

static uint8_t mirroredHolds;
static uint8_t shownHolds;  // their dialogs were opened
static bool rtCalibrated;   // it does what it does only with a calibration
static bool pulses;
static uint32_t pulsesOffMs;

void rtifUiClearWarnings()
{
  mirroredHolds = shownHolds = 0;
  rtCalibrated = false;
  pulses = true;
}

static bool isCalibrated()
{
  return rtCalibrated || g_eeGeneral.chkSum == evalChkSum();
}

void rtifUiMirrorRf(bool on, uint8_t holds)
{
  if (pulses && !on) pulsesOffMs = time_get_ms();
  pulses = on;
  mirroredHolds = rtifUiMirrorOpen() ? holds : 0;  // else of another model
  if (on || holds & HOLD_THROTTLE) rtCalibrated = true;
}

uint8_t rtifUiHolds()
{
  return isCalibrated() && rtifUiMirrorOpen() && !uiLink.lost() ? mirroredHolds
                                                                : 0;
}

bool isThrottleWarningAlertNeeded() { return rtifUiHolds() & HOLD_THROTTLE; }

bool isSwitchWarningRequired(uint16_t& bad_pots)
{
  bad_pots = 0;      // the RT does not tell which
  getMovedSwitch();  // reads the positions that the dialog shows
  return rtifUiHolds() & (HOLD_SWITCHES | HOLD_POTS);
}

std::string rtifUiHoldNames(uint8_t holds)
{
  holds &= rtifUiHolds();
  std::string names;
  if (holds & HOLD_THROTTLE) names = names + "\n" + STR_RF_OFF_THROTTLE;
  if (holds & HOLD_SWITCHES) names = names + "\n" + STR_SWITCHWARNING;
  if (holds & HOLD_POTS) names = names + "\n" + STR_POTWARNING;
  if (holds & HOLD_LUA) names = names + "\n" + STR_RF_OFF_SCRIPT;
  return names;
}

const char* rtifUiRfBanner()
{
  // Without a model, there is a banner for that
  if (pulses || rtifUiNoModel() || rtifUiIsLoading()) return nullptr;
  const uint8_t holds = rtifUiHolds();
  if (holds & HOLD_THROTTLE) return STR_RF_OFF_THROTTLE;
  if (holds & (HOLD_SWITCHES | HOLD_POTS)) return STR_RF_OFF_SWITCHES;
  const bool needsCalibration = !isCalibrated() && rtifUiMirrorOpen();
  if ((needsCalibration ? mirroredHolds : holds) & HOLD_LUA) {
    static char lines[300];
    snprintf(lines, sizeof(lines), "%s%s%s\n%s",
             needsCalibration ? STR_RF_OFF_NOT_CALIBRATED : "",
             needsCalibration ? "\n" : "", STR_RF_OFF_SCRIPT, STR_RF_SKIP_KEYS);
    return lines;
  }
  if (needsCalibration) return STR_RF_OFF_NOT_CALIBRATED;
  return time_get_ms() - pulsesOffMs >= UNKNOWN_REASON_MS ? STR_RF_OFF
                                                          : nullptr;
}

void rtifUiRepeatWarnings() { shownHolds = 0; }

void rtifUiShowWarnings()
{
  static bool open;  // one after the other
  shownHolds &= rtifUiHolds();
  // Not over the page that needs the sticks, only after these steps
  if (open || menuCalibrationState == CALIB_STEP_MIDPOINT ||
      menuCalibrationState == CALIB_STEP_MOVE_STICKS)
    return;
  open = true;
  while (const uint8_t holds = rtifUiHolds() & DIALOG_HOLDS & ~shownHolds) {
    if (holds & HOLD_THROTTLE) {
      shownHolds |= HOLD_THROTTLE;
      checkThrottleStick();
    } else {
      // One dialog for both
      shownHolds |= HOLD_SWITCHES | HOLD_POTS;
      checkSwitches();
    }
  }
  open = false;
}
