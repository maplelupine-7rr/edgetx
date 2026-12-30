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
// Startup holds: the dialogs, and the notice that RF is off. First with chosen
// states, then with the RT program.

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>

#include "edgetx.h"
#include "gui/colorlcd/radio/radio_calibration.h"
#include "rtif/ui/rtif_ui.h"
#include "rtif/ui/rtif_ui_parts.h"
#include "storage/sdcard_common.h"
#include "storage/storage.h"
#include "targets/simu/simulib.h"
#include "tests/rt_host/test_images.h"
#include "tests/rtif_ui/fake_rt.h"
#include "tests/rtif_ui/ui_program.h"

using namespace rtif;

static bool throttleDialog() { return uiWarns(STR_THROTTLE_UPPERCASE); }
static bool switchDialog() { return uiWarns(STR_SWITCHWARN); }
static int warningSounds()
{
  int count = 0;
  for (auto& sound : uiSounds())
    count += sound.find("thralert") != std::string::npos ||
             sound.find("swalert") != std::string::npos;
  return count;
}

// ---- Chosen states

struct UiHolds : public testing::Test {
  FakeRt rt;
  UiProgram ui;

  void start()
  {
    ASSERT_TRUE(ui.startToMainView());
    ui.run(300);
    ASSERT_EQ(uiBanner(), "");
  }

  void startWithoutCalibration()
  {
    start();
    rt.fast.flags = 0;
    ui.call([] {
      g_eeGeneral.chkSum++;
      loadModel("model1.yml", false);
    });
    ASSERT_TRUE(ui.runUntil(1000, [] { return rtifUiMirrorOpen(); }));
  }

  void hold(uint8_t holds, bool pulses = false)
  {
    rt.fast.startupHold = holds;
    rt.fast.flags = pulses ? FAST_PULSES : 0;
    ui.run(150);
  }

  // Presses a key and releases it
  void press(uint8_t key)
  {
    Inputs inputs;
    for (uint32_t keys : {1u << key, 0u}) {
      inputs.tail.keys = keys;
      rt.send(MSG_ST_INPUTS, inputs.payload());
      ui.run(200);
    }
  }

  // The holds that the UI has asked to release
  std::vector<uint8_t> requests() const
  {
    std::vector<uint8_t> result;
    for (auto& msg : rt.end.msgs)
      if (msg.first == MSG_CMD && msg.second[0] == CMD_STARTUP_ACK)
        result.push_back(msg.second[2]);
    return result;
  }
};

typedef std::vector<uint8_t> Holds;

TEST_F(UiHolds, OneDialogAfterTheOther)
{
  start();
  hold(HOLD_THROTTLE | HOLD_SWITCHES | HOLD_POTS);
  EXPECT_TRUE(throttleDialog());
  EXPECT_FALSE(switchDialog());
  EXPECT_EQ(uiBanner(), "RF off: throttle");
  press(KEY_EXIT);
  EXPECT_FALSE(throttleDialog());
  EXPECT_TRUE(switchDialog());
  EXPECT_EQ(uiBanner(), "RF off: throttle");
  press(KEY_EXIT);
  EXPECT_FALSE(switchDialog());
  ui.run(2000);
  EXPECT_FALSE(throttleDialog() || switchDialog());
  EXPECT_EQ(uiBanner(), "RF off: throttle");
  // Only the pots are left, then nothing
  hold(HOLD_POTS);
  EXPECT_EQ(uiBanner(), "RF off: switches");
  EXPECT_FALSE(throttleDialog() || switchDialog());
  hold(0, true);
  EXPECT_EQ(uiBanner(), "");
  hold(HOLD_POTS);  // a new one
  EXPECT_TRUE(switchDialog());
  hold(0, true);
  EXPECT_FALSE(switchDialog());
  EXPECT_EQ(requests(), Holds{HOLD_SWITCHES | HOLD_POTS});
}

TEST_F(UiHolds, OnlyTheUserReleasesAHold)
{
  start();
  // A key closes the dialog of the throttle
  hold(HOLD_THROTTLE);
  EXPECT_TRUE(uiButton(STR_OK));
  EXPECT_FALSE(uiShows(STR_PRESS_ANY_KEY_TO_SKIP));
  press(KEY_EXIT);
  ASSERT_FALSE(throttleDialog());
  hold(0, true);
  // The condition ends
  hold(HOLD_SWITCHES);
  EXPECT_TRUE(uiButton(STR_PRESS_ANY_KEY_TO_SKIP));
  hold(0, true);
  ASSERT_FALSE(switchDialog());
  // Another build or model of the RT, or none
  hold(HOLD_SWITCHES);
  ASSERT_TRUE(switchDialog());
  rt.fast.flags = FAST_NO_MODEL;
  ui.run(100);
  ASSERT_FALSE(switchDialog());
  rt.fast.flags = 0;
  ui.run(100);
  ASSERT_TRUE(switchDialog());
  EXPECT_EQ(requests(), Holds{});
  // Only what is set, once
  press(KEY_ENTER);
  EXPECT_FALSE(switchDialog());
  ui.run(1000);
  EXPECT_EQ(requests(), Holds{HOLD_SWITCHES});
  hold(0, true);
  hold(HOLD_POTS);
  press(KEY_EXIT);
  EXPECT_EQ(requests(), (Holds{HOLD_SWITCHES, HOLD_POTS}));
}

// The link can return between the end of the dialog and its evaluation
TEST_F(UiHolds, AShortLossOfTheLinkReleasesNothing)
{
  start();
  hold(HOLD_SWITCHES);
  for (int i = 0; i < 600; i++) {
    rt.alive = false;
    ui.run(300 + i % 25);
    rt.alive = true;
    rt.send(MSG_ST_FAST, rt.fast);  // at once: a loss of a few ms
    ui.run(101 + i / 25);  // each length in many phases of the main loop
    ASSERT_TRUE(switchDialog());
  }
  EXPECT_EQ(requests(), Holds{});
}

TEST_F(UiHolds, LinkResetAfterTheKey)
{
  start();
  hold(HOLD_SWITCHES);
  rt.result = [](const Bytes&) { return -1; };
  press(KEY_EXIT);
  EXPECT_FALSE(switchDialog());
  ASSERT_EQ(requests().size(), 1u);
  rt.restart();
  EXPECT_TRUE(ui.runUntil(1000, switchDialog));
  ui.run(500);
  EXPECT_EQ(uiBanner(), "No answer from the radio part");
  EXPECT_EQ(requests().size(), 1u);  // the UI does not repeat it
}

TEST_F(UiHolds, EndOfTheProgramReleasesNothing)
{
  start();
  hold(HOLD_THROTTLE | HOLD_SWITCHES);
  ASSERT_TRUE(throttleDialog());
  simuStop();
  ui.run(1000);
  EXPECT_EQ(requests(), Holds{});
}

// The keys of the radio release all of them at once
TEST_F(UiHolds, ADialogNamesTheOtherHolds)
{
  const char* script = "RF off: throttle script is not running";
  start();
  hold(HOLD_THROTTLE);
  EXPECT_TRUE(uiShows(STR_THROTTLE_NOT_IDLE));
  hold(HOLD_THROTTLE | HOLD_SWITCHES);
  EXPECT_TRUE(uiShowsLine(STR_THROTTLE_NOT_IDLE));
  EXPECT_TRUE(uiShowsLine(STR_SWITCHWARNING));
  EXPECT_FALSE(uiShowsLine(STR_POTWARNING) || uiShowsLine(script));
  hold(HOLD_THROTTLE | HOLD_POTS | HOLD_LUA);
  EXPECT_TRUE(throttleDialog());
  EXPECT_FALSE(uiShowsLine(STR_SWITCHWARNING));
  EXPECT_TRUE(uiShowsLine(STR_POTWARNING) && uiShowsLine(script));
  press(KEY_EXIT);
  EXPECT_TRUE(switchDialog());
  // Not the text of the warning: the key of this dialog does not skip it
  EXPECT_TRUE(uiShowsLine(STR_RF_OFF_THROTTLE) && uiShowsLine(script));
  EXPECT_FALSE(uiShowsLine(STR_THROTTLE_NOT_IDLE));
  hold(HOLD_POTS);
  EXPECT_TRUE(switchDialog());
  EXPECT_FALSE(uiShowsLine(STR_RF_OFF_THROTTLE) || uiShowsLine(script));
}

TEST_F(UiHolds, AHoldThatEndsWhileTheOtherDialogIsOpen)
{
  start();
  hold(HOLD_THROTTLE);
  ASSERT_TRUE(throttleDialog());
  hold(HOLD_THROTTLE | HOLD_SWITCHES);
  EXPECT_FALSE(switchDialog());
  hold(0);
  EXPECT_FALSE(throttleDialog() || switchDialog());
}

TEST_F(UiHolds, ReportWhileRfIsOn)
{
  start();
  hold(HOLD_THROTTLE, true);
  EXPECT_TRUE(throttleDialog());
  EXPECT_EQ(uiBanner(), "");
  hold(0, true);
  EXPECT_FALSE(throttleDialog());
}

TEST_F(UiHolds, WithoutAKnownReason)
{
  start();
  hold(0);
  ui.run(700);
  EXPECT_EQ(uiBanner(), "");
  ui.run(300);
  EXPECT_EQ(uiBanner(), "RF off");
  hold(0, true);
  EXPECT_EQ(uiBanner(), "");
  hold(0);
  EXPECT_EQ(uiBanner(), "");
}

TEST_F(UiHolds, ALostLinkEndsTheDialog)
{
  start();
  hold(HOLD_SWITCHES);
  ASSERT_TRUE(switchDialog());
  rt.alive = false;
  ui.run(500);
  EXPECT_FALSE(switchDialog());
  EXPECT_EQ(uiBanner(), "Link to the radio part lost");
  rt.alive = true;
  ui.run(500);
  EXPECT_TRUE(switchDialog());
}

TEST_F(UiHolds, NotCalibrated)
{
  startWithoutCalibration();
  // No dialog: this RT has not checked the throttle
  hold(HOLD_SWITCHES);
  EXPECT_FALSE(switchDialog());
  EXPECT_EQ(uiBanner(), "RF off: not calibrated");
  // It has: it must be calibrated, whatever the UI has missed
  hold(HOLD_THROTTLE | HOLD_SWITCHES);
  EXPECT_TRUE(throttleDialog());
  EXPECT_EQ(uiBanner(), "RF off: throttle");
  press(KEY_EXIT);
  EXPECT_TRUE(switchDialog());
}

// The dialogs would keep the script from running
TEST_F(UiHolds, ScriptOfTheThrottle)
{
  const std::string text =
      "RF off: throttle script is not running\n"
      "Skip keys: RF on, throttle may be at half";
  start();
  hold(HOLD_LUA);
  EXPECT_FALSE(throttleDialog() || switchDialog());
  EXPECT_EQ(uiBanner(), text);
  hold(HOLD_THROTTLE | HOLD_LUA);
  EXPECT_TRUE(throttleDialog());
  EXPECT_EQ(uiBanner(), "RF off: throttle");
  hold(HOLD_LUA);
  EXPECT_FALSE(throttleDialog());
  EXPECT_EQ(uiBanner(), text);
  hold(0, true);
  EXPECT_EQ(uiBanner(), "");
}

TEST_F(UiHolds, NotCalibratedAndScriptOfTheThrottle)
{
  startWithoutCalibration();
  hold(HOLD_LUA);
  EXPECT_EQ(uiBanner(),
            "RF off: not calibrated\n"
            "RF off: throttle script is not running\n"
            "Skip keys: RF on, throttle may be at half");
}

TEST_F(UiHolds, TheEndOfTheCalibrationShowsAWaitingHold)
{
  startWithoutCalibration();
  hold(HOLD_SWITCHES);
  ASSERT_FALSE(switchDialog());
  // The patch of the RT brings the values of the calibration
  RtImg::RadioData radio;
  RtImg::copyToRt(radio, g_eeGeneral);
  radio.chkSum = evalChkSum();
  EvConfigPatch patch = {TARGET_RADIO, 0, 1, offsetof(RtImg::RadioData, chkSum),
                         sizeof(radio.chkSum)};
  rt.send(MSG_EV_CONFIG_PATCH, bytesOf(patch) + bytesOf(radio.chkSum));
  ui.run(100);
  EXPECT_TRUE(switchDialog());
  EXPECT_EQ(uiBanner(), "RF off: switches");
}

TEST_F(UiHolds, NotCalibratedButRfIsOn)
{
  startWithoutCalibration();
  hold(0);
  EXPECT_EQ(uiBanner(), "RF off: not calibrated");
  hold(0, true);
  EXPECT_EQ(uiBanner(), "");
  hold(HOLD_SWITCHES);
  EXPECT_TRUE(switchDialog());
}

// ---- With the RT program

constexpr int THROTTLE = 2;
constexpr int POT = 4;

struct UiRtHolds : public testing::Test {
  UiProgram ui;

  void SetUp() override
  {
    const std::string dir = ui.dir() + "/SOUNDS/en/SYSTEM/";
    std::filesystem::create_directories(dir);
    std::ofstream(dir + "thralert.wav").put('x');
    std::ofstream(dir + "swalert.wav").put('x');
  }

  void start()
  {
    ASSERT_TRUE(ui.startToMainView());
    ASSERT_TRUE(ui.runUntil(1000, rtifUiMirrorOpen));
    ui.run(1500);
  }

  static bool rf() { return rtHostOut.pulses; }

  void press(uint8_t key)
  {
    simuSetKey(key, true);
    ui.run(200);
    simuSetKey(key, false);
    ui.run(300);
  }

  void pressSkipKeys()
  {
    for (int key = 0; key < MAX_KEYS; key++)
      if (TEST_SKIP_KEYS >> key & 1) simuSetKey(key, true);
    ui.run(100);
    for (int key = 0; key < MAX_KEYS; key++) simuSetKey(key, false);
    ui.run(100);
  }

  // The warning expects the present position
  void warnAboutThePot()
  {
    g_model.potsWarnMode = POTS_WARN_MANUAL;
    g_model.potsWarnEnabled = 1;
    SAVE_POT_POSITION(0);
    storageDirty(EE_MODEL);
    ui.call([] { storageCheck(true); });
    ui.run(500);
  }
};

TEST_F(UiRtHolds, StartWithARaisedThrottle)
{
  uiAnalogs[THROTTLE] = 2048;
  ui.start();
  ASSERT_TRUE(ui.runUntil(20000, throttleDialog));
  ui.run(1000);
  EXPECT_TRUE(throttleDialog());
  EXPECT_FALSE(rf());
  EXPECT_EQ(uiBanner(), "RF off: throttle");
  EXPECT_EQ(warningSounds(), 1);

  uiAnalogs[THROTTLE] = 0;
  ui.run(600);
  EXPECT_FALSE(throttleDialog());
  EXPECT_TRUE(rf());
  EXPECT_EQ(uiBanner(), "");
  ASSERT_TRUE(ui.runUntil(20000, simuIsBootComplete));
}

TEST_F(UiRtHolds, ASwitchThatIsNotUp)
{
  ui.start();
  simuSetSwitch(0, 1);  // SA down
  ASSERT_TRUE(ui.runUntil(20000, switchDialog));
  ui.run(1000);
  EXPECT_FALSE(throttleDialog());
  EXPECT_FALSE(rf());
  EXPECT_EQ(uiBanner(), "RF off: switches");
  EXPECT_EQ(warningSounds(), 1);
  simuSetSwitch(0, -1);
  ui.run(600);
  EXPECT_FALSE(switchDialog());
  EXPECT_TRUE(rf());
  EXPECT_EQ(uiBanner(), "");
}

// ENTER, RTN and a touch, as on a radio without a split
struct UiRtSkip : public UiRtHolds,
                  public testing::WithParamInterface<std::tuple<int, bool>> {
};

TEST_P(UiRtSkip, StartsRf)
{
  const auto [key, isPot] = GetParam();
  start();
  if (isPot) {
    warnAboutThePot();
    uiAnalogs[POT] = 3500;
  } else {
    simuSetSwitch(0, 1);
  }
  ui.run(200);
  ui.selectCopy();
  ASSERT_TRUE(ui.runUntil(2000, switchDialog));
  ui.run(1000);
  ASSERT_FALSE(rf());
  EXPECT_EQ(rtHostOut.startupHold, isPot ? HOLD_POTS : HOLD_SWITCHES);
  EXPECT_EQ(uiBanner(), "RF off: switches");
  if (key < 0)
    ui.touch(uiButton(STR_PRESS_ANY_KEY_TO_SKIP));
  else
    press(key);
  EXPECT_FALSE(switchDialog());
  EXPECT_TRUE(rf());
  EXPECT_EQ(uiBanner(), "");
  ui.run(1000);
  EXPECT_FALSE(switchDialog());
  EXPECT_TRUE(rf());
}

INSTANTIATE_TEST_SUITE_P(All, UiRtSkip,
                         testing::Combine(testing::Values(KEY_ENTER, KEY_EXIT,
                                                          -1),
                                          testing::Bool()));

// The user has seen neither of the later positions
TEST_F(UiRtHolds, ASwitchOrPotAfterTheRequest)
{
  start();
  warnAboutThePot();
  uiAnalogs[THROTTLE] = 2048;
  simuSetSwitch(0, 1);
  ui.run(200);
  ui.selectCopy();
  ASSERT_TRUE(ui.runUntil(2000, throttleDialog));
  press(KEY_EXIT);
  ASSERT_TRUE(switchDialog());
  press(KEY_EXIT);
  EXPECT_EQ(rtHostOut.startupHold, HOLD_THROTTLE);
  simuSetSwitch(1, 1);
  ui.run(500);
  EXPECT_FALSE(switchDialog());
  EXPECT_EQ(rtHostOut.startupHold, HOLD_THROTTLE);
  uiAnalogs[POT] = 3500;
  ui.run(500);
  EXPECT_TRUE(switchDialog());
  EXPECT_EQ(rtHostOut.startupHold, HOLD_THROTTLE | HOLD_POTS);
  press(KEY_EXIT);
  EXPECT_FALSE(rf());
  uiAnalogs[THROTTLE] = 0;
  ui.run(500);
  EXPECT_TRUE(rf());
}

TEST_F(UiRtHolds, KeysOfTheRadioReleaseWhatTheDialogNames)
{
  start();
  uiAnalogs[THROTTLE] = 2048;
  simuSetSwitch(0, 1);
  ui.run(200);
  ui.selectCopy();
  ASSERT_TRUE(ui.runUntil(2000, throttleDialog));
  ui.run(100);
  EXPECT_TRUE(uiShowsLine(STR_SWITCHWARNING));
  EXPECT_FALSE(rf());
  pressSkipKeys();
  EXPECT_TRUE(rf());
  EXPECT_FALSE(throttleDialog() || switchDialog());
}

TEST_F(UiRtHolds, AKeyDoesNotReleaseTheThrottle)
{
  start();
  ASSERT_TRUE(rf());
  uiAnalogs[THROTTLE] = 2048;
  simuSetSwitch(0, 1);
  ui.run(500);
  EXPECT_FALSE(throttleDialog() || switchDialog());  // RF is on
  EXPECT_TRUE(rf());

  ui.selectCopy();
  ASSERT_TRUE(ui.runUntil(2000, throttleDialog));
  EXPECT_FALSE(switchDialog());
  ui.run(1000);
  uiSounds();
  press(KEY_EXIT);
  EXPECT_FALSE(throttleDialog());
  EXPECT_TRUE(switchDialog());
  EXPECT_EQ(rtHostOut.startupHold, HOLD_THROTTLE | HOLD_SWITCHES);
  press(KEY_EXIT);
  ui.run(2000);
  EXPECT_FALSE(throttleDialog() || switchDialog());
  EXPECT_FALSE(rf());
  EXPECT_EQ(rtHostOut.startupHold, HOLD_THROTTLE);
  EXPECT_EQ(uiBanner(), "RF off: throttle");
  uiAnalogs[THROTTLE] = 0;
  ui.run(500);
  EXPECT_TRUE(rf());
  EXPECT_EQ(uiBanner(), "");
}

TEST_F(UiRtHolds, FlightReset)
{
  start();
  uiSounds();
  uiAnalogs[THROTTLE] = 2048;
  ui.run(200);
  ui.call([] { flightReset(); });
  ASSERT_TRUE(ui.runUntil(500, throttleDialog));
  EXPECT_TRUE(rf());
  EXPECT_EQ(uiBanner(), "");
  EXPECT_TRUE(ui.runUntil(1300, [] { return !throttleDialog(); }));
  ui.run(1000);
  EXPECT_FALSE(throttleDialog());
  EXPECT_EQ(warningSounds(), 1);
  EXPECT_TRUE(rf());
}

TEST_F(UiRtHolds, FlightResetWhileRfIsOff)
{
  start();
  uiAnalogs[THROTTLE] = 2048;
  ui.run(200);
  ui.selectCopy();
  ASSERT_TRUE(ui.runUntil(2000, throttleDialog));
  press(KEY_EXIT);
  ASSERT_FALSE(throttleDialog());
  uiSounds();
  ui.call([] { flightReset(); });
  ui.run(300);
  EXPECT_TRUE(throttleDialog());
  press(KEY_EXIT);
  ui.run(1500);
  EXPECT_FALSE(throttleDialog());
  EXPECT_EQ(warningSounds(), 1);
}

// The throttle goes down and to its centre, as the page demands. The dialog
// must not cover it.
TEST_F(UiRtHolds, NoDialogOverTheCalibration)
{
  start();
  uiAnalogs[THROTTLE] = 2048;
  ui.run(200);
  ui.selectCopy();
  ASSERT_TRUE(ui.runUntil(2000, throttleDialog));
  press(KEY_EXIT);
  ui.call([] { startCalibration(); });
  ui.run(200);
  press(KEY_ENTER);
  ASSERT_TRUE(uiShows(STR_SETMIDPOINT));
  uiAnalogs[THROTTLE] = 0;
  ui.run(500);
  EXPECT_FALSE(rtifUiHolds());
  uiAnalogs[THROTTLE] = 2048;
  ui.run(500);
  EXPECT_TRUE(rtifUiHolds() & HOLD_THROTTLE);
  EXPECT_FALSE(throttleDialog());
  press(KEY_ENTER);
  ASSERT_TRUE(uiShows(STR_MOVESTICKSPOTS));
  ui.run(500);
  EXPECT_FALSE(throttleDialog());
  // It is still set after the abort
  press(KEY_EXIT);
  EXPECT_TRUE(throttleDialog());
  EXPECT_FALSE(rf());
}

// A radio without settings: first the calibration, only then the throttle
TEST_F(UiRtHolds, FirstCalibration)
{
  std::filesystem::remove(ui.dir() + "/RADIO/radio.yml");
  uiAnalogs[THROTTLE] = 2048;
  simuSetSwitch(0, 1);
  ui.start();
  // Two messages: no valid settings, new ones are written
  ASSERT_TRUE(ui.runUntil(20000, [] { return uiShows(STR_BAD_RADIO_DATA); }));
  ui.run(1000);  // the keys come over the link
  press(KEY_ENTER);
  ASSERT_TRUE(uiShows(STR_STORAGE_FORMAT));
  press(KEY_ENTER);
  ASSERT_TRUE(ui.runUntil(20000, [] { return uiShows(STR_START); }));
  ui.run(700);
  EXPECT_FALSE(throttleDialog() || switchDialog());
  EXPECT_FALSE(rf());
  EXPECT_EQ(uiBanner(), "RF off: not calibrated");

  press(KEY_ENTER);
  EXPECT_TRUE(uiShows(STR_SETMIDPOINT));
  press(KEY_ENTER);
  for (uint16_t value : {0, 4095, 2048}) {
    uiAnalogs.fill(value);
    ui.run(300);
  }
  EXPECT_FALSE(throttleDialog());
  press(KEY_ENTER);
  ui.run(300);
  EXPECT_TRUE(throttleDialog());
  EXPECT_FALSE(rf());
  EXPECT_EQ(uiBanner(), "RF off: throttle");
  uiAnalogs[THROTTLE] = 0;
  ui.run(600);
  EXPECT_FALSE(throttleDialog());
  EXPECT_TRUE(rf());
  EXPECT_EQ(uiBanner(), "");
}
