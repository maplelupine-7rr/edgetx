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

// The RT keeps its settings over a reset, and in flash. What each side gets
// from the other one after a new start of the RT.

#include <gtest/gtest.h>

#include <filesystem>

#include "edgetx.h"
#include "rtif/ui/rtif_ui.h"
#include "targets/simu/simulib.h"
#include "tests/rt_host/test_images.h"
#include "tests/rtif_ui/ui_sync.h"

using namespace rtif;

struct UiStore : public UiRtSync {
  static constexpr uint32_t WRITTEN_MS = 3000;  // the RT writes its flash

  void SetUp() override
  {
    rtHostMemory = ui.dir() + "/rt";
    std::filesystem::create_directory(rtHostMemory);
    start();
    ui.run(WRITTEN_MS);
  }

  // Trim of stick 1, which only the RT changes here, and of stick 2
  int uiTrim(int stick) { return g_model.flightModeData[0].trim[stick].value; }
  void setRtTrim(int value)
  {
    rtHostCalls = {testCall(TestCall::SET_TRIM, 0, 0, value)};
  }
  void setUiTrim(int value)
  {
    g_model.flightModeData[0].trim[1].value = value;
    storageDirty(EE_MODEL);
  }

  // The RT runs, but the link is interrupted
  static void withoutLink()
  {
    rtHostStep = [](const Bytes&, Bytes&) {
      Bytes lost;
      rtHostProcessStep({}, lost);
    };
  }
  static void withLink() { rtHostStep = rtHostProcessStep; }

  void waitForStart(unsigned starts)
  {
    ASSERT_TRUE(ui.runUntil(2500, [&] { return rtHostStarts > starts; }));
  }
  // As after a fault. The RT goes on where it was.
  void reset()
  {
    const unsigned starts = rtHostStarts;
    rtHostCalls.push_back(testCall(TestCall::RESET));
    waitForStart(starts);
  }
  // It starts from its flash
  void interruptSupply()
  {
    const unsigned starts = rtHostStarts;
    rtHostKill();
    waitForStart(starts);
  }

  void connect()
  {
    ASSERT_TRUE(ui.runUntil(2500, [] { return !uiLink.lost(); }));
    ASSERT_TRUE(ui.runUntil(2500, rtifUiMirrorOpen));
    ui.run(1500);
    ASSERT_TRUE(rtifUiMirrorOpen());
    EXPECT_FALSE(rtifUiFlashModel());
    EXPECT_EQ(uiBanner(), "");
    expectSameImages();
  }
};

TEST_F(UiStore, ResetWithRfOn)
{
  const int timer = timersStates[0].val;
  withoutLink();  // so the UI does not know the change
  setRtTrim(50);
  ui.run(200);
  reset();
  ui.run(20);
  EXPECT_TRUE(rtHostOut.pulses);
  EXPECT_EQ(rtHostOut.trim, 50);
  withLink();
  connect();
  EXPECT_EQ(uiTrim(0), 50);
  EXPECT_GE(timersStates[0].val, timer);
}

// The flash has the values from the last switch of the model
TEST_F(UiStore, TheFileWinsAfterAnInterruptionOfTheSupply)
{
  setRtTrim(40);
  setUiTrim(41);
  g_model.failsafeChannels[2] = 222;
  g_model.flightModeData[3].gvars[4] = -44;
  ui.run(1000);
  expectSameImages();
  const int timer = timersStates[0].val;
  ASSERT_GT(timer, 1000);

  withoutLink();
  interruptSupply();
  ui.run(100);
  EXPECT_EQ(rtHostOut.trim, 0);
  EXPECT_LT(rtHostOut.timers[0], timer);
  withLink();
  connect();
  EXPECT_EQ(rtHostOut.trim, 40);
  EXPECT_EQ(uiTrim(1), 41);
  EXPECT_EQ(g_model.failsafeChannels[2], 222);
  EXPECT_EQ(g_model.flightModeData[3].gvars[4], -44);
  EXPECT_GE(timersStates[0].val, timer);
  EXPECT_LT(timersStates[0].val, timer + 10);
  EXPECT_EQ(rtHostOut.timers[0], timersStates[0].val);
}

// The user has moved a trim before the connection
TEST_F(UiStore, OnlyItsNewChangesWinOverTheFile)
{
  setUiTrim(41);
  setRtTrim(40);
  ui.run(1000);
  const int timer = timersStates[0].val;
  withoutLink();
  interruptSupply();
  ui.run(300);
  setRtTrim(-60);
  ui.run(300);
  withLink();
  connect();
  EXPECT_EQ(uiTrim(0), -60);
  EXPECT_EQ(rtHostOut.trim, -60);
  EXPECT_EQ(uiTrim(1), 41);
  EXPECT_GE(timersStates[0].val, timer);
}

// Each link reset during the values and images of the connection
TEST_F(UiStore, LinkResetAfterAnInterruptionOfTheSupply)
{
  for (int ms = 0; ms < 200; ms += 40) {
    SCOPED_TRACE(ms);
    for (auto& mode : g_model.flightModeData)
      for (int gv = 0; gv < MAX_GVARS; gv++) mode.gvars[gv] = 10 + ms;
    ui.run(700);
    withoutLink();
    interruptSupply();
    withLink();
    ASSERT_TRUE(ui.runUntil(2500, rtifUiMirrorOpen));
    ui.run(ms);
    withoutLink();
    ui.run(500);
    withLink();
    connect();
    EXPECT_EQ(g_model.flightModeData[8].gvars[8], 10 + ms);
    if (HasFailure()) return;
  }
}

// The first push does not succeed, so the RT keeps its image from the flash
TEST_F(UiStore, FirstPushRefused)
{
  const int timer = timersStates[0].val;
  withoutLink();
  interruptSupply();
  g_model.trimInc = 3;
  withLink();
  ASSERT_TRUE(ui.runUntil(2500, rtifUiMirrorOpen));
  ui.run(1500);
  EXPECT_EQ(uiBanner().find("Radio part rejected "), 0u);
  EXPECT_TRUE(rtHostOut.pulses);
  EXPECT_TRUE(rtifUiFlashModel());
  EXPECT_LT(rtHostOut.timers[0], timer);
  EXPECT_GE(timersStates[0].val, timer);
  g_model.trimInc = 0;
  ui.run(1000);
  connect();
  EXPECT_GE(rtHostOut.timers[0], timer);
}

TEST_F(UiStore, PotPositionsOfTheFile)
{
  uiAnalogs[adcGetInputOffset(ADC_INPUT_FLEX)] = 3500;
  g_model.potsWarnMode = POTS_WARN_AUTO;
  g_model.potsWarnEnabled = 1;
  ui.run(700);
  storageFlushCurrentModel();  // as at the end of the program
  ui.run(700);
  interruptSupply();
  connect();
  EXPECT_TRUE(rtHostOut.pulses);
  EXPECT_FALSE(rtHostOut.startupHold);
}

// A sensor that the UI does not know. Afterwards the RT must take a push.
TEST_F(UiStore, ResetBeforeTheUiHasAPatch)
{
  for (bool supply : {false, true}) {
    withoutLink();
    rtHostCalls = {testCall(TestCall::DISCOVER, 0, 0, 1)};
    ui.run(100);
    supply ? interruptSupply() : reset();
    withLink();
    connect();
    g_model.beepANACenter ^= 1;
    ui.run(700);
    expectSameImages();
  }
}

TEST_F(UiStore, RebootByCommand)
{
  setRtTrim(40);
  rtHostCalls.push_back(testCall(TestCall::DISCOVER, 0, 0, 1));
  ui.run(1000);
  const unsigned starts = rtHostStarts;
  ASSERT_TRUE(uiLink.request(CmdReboot{CMD_REBOOT, 0, REBOOT_NORMAL}));
  ui.run(100);
  // RF is on, so the user has to confirm it
  auto hold = [](bool on) {
    for (int i = 0; i < 32; i++)
      if (TEST_CONFIRM_KEYS >> i & 1) simuSetKey(i, on);
  };
  hold(true);
  ui.run(1200);
  hold(false);
  waitForStart(starts);
  EXPECT_EQ(rtHostOut.trim, 0);
  connect();
  EXPECT_EQ(rtHostOut.trim, 40);
}

// The RT starts while the user is at another model and comes back
TEST_F(UiStore, StartWhileTheUserIsAtAnotherModel)
{
  for (bool supply : {false, true}) {
    for (uint32_t ms = 0; ms < 300; ms += 60) {
      SCOPED_TRACE(ms);
      const int value = uiTrim(1) + 1;
      ui.call([&] {
        setUiTrim(value);
        selectModel(SECOND);
        setRtTrim(value + 50);
      });
      ui.run(ms);
      supply ? interruptSupply() : reset();
      ui.call([] { selectModel(FIRST); });
      connect();
      EXPECT_EQ(uiTrim(1), value);
      // Its flash does not have the new value
      if (supply) EXPECT_NE(uiTrim(0), value + 50);
      if (HasFailure()) return;
    }
  }
}

// Its report arrives during the load, and the link ends before the push of the
// other model. So the RT stays with its model.
TEST_F(UiStore, ReturnToTheModelThatTheRtStillRuns)
{
  for (bool supply : {false, true}) {
    ui.call([] { rtifUiModelUnload(); });
    setRtTrim(70 + supply);
    ui.run(250);
    withoutLink();
    ui.call([] { selectModel(SECOND); });
    ui.run(100);
    supply ? interruptSupply() : reset();
    ui.run(400);
    withLink();
    ui.call([] { selectModel(FIRST); });
    connect();
    EXPECT_EQ(uiTrim(0), 70);
    EXPECT_EQ(rtHostOut.trim, 70);
  }
}
