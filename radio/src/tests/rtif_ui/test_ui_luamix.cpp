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

// Outputs of the Lua mixer scripts, from the script to the mixer of the RT
// program

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>

#include "button.h"
#include "choice.h"
#include "edgetx.h"
#include "filechoice.h"
#include "gui/colorlcd/model/model_mixer_scripts.h"
#include "lua/lua_api.h"
#include "mainwindow.h"
#include "numberedit.h"
#include "os/sleep.h"
#include "rtif/ui/rtif_ui.h"
#include "rtif/ui/rtif_ui_parts.h"
#include "targets/simu/simulib.h"
#include "tests/rt_host/os_stepped.h"
#include "tests/rt_host/test_images.h"
#include "tests/rtif_ui/reference.h"
#include "tests/rtif_ui/ui_sync.h"

using namespace rtif;

extern lua_State* mainState;
void luaDisable();

// Channels of the outputs. The first ones belong to the sticks.
constexpr int HOLD_CH = 4;   // output 1 of script 1, fallback HOLD
constexpr int VALUE_CH = 5;  // output 2 of script 1, fallback VALUE
constexpr int OTHER_CH = 6;  // output 1 of script 2, HOLD
constexpr int THROTTLE_CH = 2;
constexpr int CONFIGURED = -512;

static const char LUA_BANNER[] =
    "RF off: throttle script is not running\n"
    "Skip keys: RF on, throttle may be at half";

static int out(int ch) { return rtHostOut.channels[ch]; }

// A script that returns its input twice. The code runs before that.
static std::string scriptText(const std::string& run = "",
                              const std::string& init = "")
{
  return "return {input={{'in', VALUE, -1024, 1024, 0}, {'src', SOURCE}},\n"
         "output={'one', 'two'},\n"
         "init=function() " + init + " end,\n"
         "run=function(x, src) " + run + " return x, x end}\n";
}

struct ModelText {
  std::vector<std::pair<int, std::string>> mixes;  // channel, source
  std::vector<std::string> files;                  // of the scripts
  std::string values;  // the outputs with the fallback VALUE of script 1
};

struct UiLuaMix : public UiRtSync {
  struct Message {
    uint32_t ms;
    uint8_t type;
    Bytes payload;
  };
  std::vector<Message> sent;  // by the UI
  uint32_t ms = 0;
  bool cut = false;  // nothing reaches the RT
  std::function<bool()> lossy;  // whether a frame gets lost
  Bytes toRtRest, toUiRest;     // frames without an end so far
  Assembler assembler;
  ModelText model = {{{HOLD_CH, "lua(0,0)"},
                      {VALUE_CH, "lua(0,1)"},
                      {OTHER_CH, "lua(1,0)"}},
                     {"a"},
                     "1"};

  UiLuaMix()
  {
    std::filesystem::create_directories(ui.dir() + "/SCRIPTS/MIXES");
    script("a", scriptText());
    script("b", scriptText());
    script("sum", "return {output={'one'}, run=function() return 100 end}");
    script("endrun", scriptText("while true do wait() end"));
    script("endini", scriptText("", "while true do wait() end"));
    script("slow", scriptText("", "for i = 1, 600 do wait() end"));
    script("error", scriptText("if x ~= 0 then error('x') end"));
    script("syntax", "return {");
    rtHostStep = [this](const Bytes& rx, Bytes& tx) {
      ms++;
      size_t len;
      for (uint8_t byte : rx)
        if (const uint8_t* msg = assembler.push(byte, len))
          sent.push_back({ms, msg[3], {msg + HEADER_LEN, msg + len}});
      if (!lossy) {
        rtHostProcessStep(cut ? Bytes{} : rx, tx);
        return;
      }
      Bytes fromRt;
      rtHostProcessStep(loseFrames(rx, toRtRest), fromRt);
      tx = loseFrames(fromRt, toUiRest);
    };
  }
  ~UiLuaMix() { rtHostStep = rtHostProcessStep; }

  // Returns the complete frames that do not get lost
  Bytes loseFrames(const Bytes& bytes, Bytes& frame)
  {
    Bytes passed;
    for (uint8_t byte : bytes) {
      frame.push_back(byte);
      if (byte) continue;
      if (!lossy()) passed.insert(passed.end(), frame.begin(), frame.end());
      frame.clear();
    }
    return passed;
  }

  void script(const std::string& name, const std::string& text)
  {
    std::ofstream(ui.dir() + "/SCRIPTS/MIXES/" + name + ".lua") << text;
  }

  // Adds the lines to a file of a model
  void writeModel(const char* file, const ModelText& m)
  {
    const std::string path = ui.dir() + "/MODELS/" + file;
    std::stringstream old;
    old << std::ifstream(path).rdbuf();
    std::string text = old.str(), lines;
    for (auto& [ch, source] : m.mixes)
      lines += " -\n   destCh: " + std::to_string(ch) + "\n   srcRaw: \"" +
               source + "\"\n   weight: 100\n";
    text.insert(text.find("expoData:"), lines);
    text += "scriptsData:\n";
    for (size_t i = 0; i < m.files.size(); i++)
      if (!m.files[i].empty())
        text += "   " + std::to_string(i) + ":\n      file: " + m.files[i] +
                "\n";
    if (!m.values.empty()) {
      text += "splitExt:\n   scripts:\n      0:\n         outputs:\n";
      for (char output : m.values)
        text += std::string("            ") + output +
                ":\n               value: " + std::to_string(CONFIGURED) +
                "\n               mode: FALLBACK_VALUE\n";
    }
    std::ofstream(path) << text;
  }

  void boot()
  {
    writeModel(FIRST, model);
    ui.start();
    ASSERT_TRUE(ui.runUntil(20000, [] { return mainState != nullptr; }));
    // Time only passes while a task sleeps
    lua_pushcfunction(mainState, [](lua_State*) {
      sleep_ms(1);
      return 0;
    });
    lua_setglobal(mainState, "wait");
  }

  void startAll()
  {
    boot();
    ASSERT_TRUE(ui.runUntil(20000, simuIsBootComplete));
    ASSERT_TRUE(ui.runUntil(3000, rtifUiMirrorOpen));
    ui.run(1500);
  }

  // Of the script
  void input(int slot, int value)
  {
    g_model.scriptsData[slot].inputs[0].value = value;
  }

  // As the page of the script
  void replace(int slot, const char* file)
  {
    ui.call([=] {
      memset(&g_model.scriptsData[slot], 0, sizeof(ScriptData));
      memset(&scriptInputsOutputs[slot], 0, sizeof(scriptInputsOutputs[slot]));
      strncpy(g_model.scriptsData[slot].file, file, LEN_SCRIPT_FILENAME);
      rtifUiLuaReplaced(slot);
      LUA_LOAD_MODEL_SCRIPT(slot);
    });
  }

  void fallback(int slot, int output, int mode, int value = 0)
  {
    auto& f = g_model.splitExt.scripts[slot].outputs[output];
    f.mode = mode;
    f.value = value;
  }

  void addMix(int ch, int source)
  {
    int i = 0;
    while (g_model.mixData[i].srcRaw && g_model.mixData[i].destCh <= ch) i++;
    memmove(&g_model.mixData[i + 1], &g_model.mixData[i],
            (MAX_MIXERS - 1 - i) * sizeof(MixData));
    g_model.mixData[i] = {};
    g_model.mixData[i].destCh = ch;
    g_model.mixData[i].srcRaw = source;
    g_model.mixData[i].weight = 100;
  }

  void load(const char* name, bool alarms = false)
  {
    static const char* file;
    file = name;
    static bool withAlarms;
    withAlarms = alarms;
    lv_async_call(
        [](void*) {
          storageFlushCurrentModel();
          storageCheck(true);
          strncpy(g_eeGeneral.currModelFilename, file, LEN_MODEL_FILENAME);
          loadModel(file, withAlarms);
        },
        nullptr);
  }

  // A dialog that waits for a key at each load of the model
  void addChecklist(const char* file, const char* name)
  {
    std::ofstream(ui.dir() + "/MODELS/" + name + ".txt") << "Check this";
    std::ofstream(ui.dir() + "/MODELS/" + file, std::ios::app)
        << "displayChecklist: 1\n";
  }

  void press(uint8_t key)
  {
    simuSetKey(key, true);
    ui.run(100);
    simuSetKey(key, false);
    ui.run(300);
  }

  int countSent(uint8_t type) const
  {
    int count = 0;
    for (auto& m : sent) count += m.type == type;
    return count;
  }

  // Every step
  template <class Check>
  void always(uint32_t time, Check check)
  {
    while (time--) {
      ui.step();
      ASSERT_TRUE(check()) << "channel 5: " << out(HOLD_CH)
                           << ", 6: " << out(VALUE_CH)
                           << ", 7: " << out(OTHER_CH) << ", ms " << ms;
    }
  }
  void alwaysOut(int hold, int value, uint32_t time)
  {
    always(time,
           [=] { return out(HOLD_CH) == hold && out(VALUE_CH) == value; });
  }
};

// ---- The UI runs

TEST_F(UiLuaMix, ValuesReachTheMixer)
{
  startAll();
  EXPECT_EQ(uiBanner(), "");
  for (int value : {614, -1024, 1024, 1}) {
    input(0, value);
    EXPECT_TRUE(ui.runUntil(150, [=] { return out(HOLD_CH) == value; }));
    ui.run(10);
    alwaysOut(value, value, 500);
  }
  // Repeated with the heartbeat, no more
  sent.clear();
  ui.run(1000);
  EXPECT_NEAR(countSent(MSG_LUAMIX_OUT), 20, 2);
}

TEST_F(UiLuaMix, BusyAndHangingMainLoop)
{
  startAll();
  input(0, 614);
  ui.run(300);
  steppedBlock("menus", 2000);
  always(2500, [] {
    return out(HOLD_CH) == 614 && out(VALUE_CH) == 614 && rtHostOut.uiLink;
  });

  // Two hangs with a short run in between
  for (int i = 0; i < 2; i++) {
    const uint32_t start = ms;
    steppedBlock("menus", 7000);
    ASSERT_TRUE(ui.runUntil(7000, [] { return out(VALUE_CH) == CONFIGURED; }));
    EXPECT_GE(ms - start, 5000u);
    EXPECT_LE(ms - start, 5360u);
    EXPECT_FALSE(rtHostOut.uiLink);
    EXPECT_EQ(out(HOLD_CH), 614);
    ui.run(start + 7000 - ms);
    ASSERT_TRUE(ui.runUntil(400, [] { return out(VALUE_CH) == 614; }));
    if (i == 0) EXPECT_FALSE(rtHostOut.uiLink);
  }
}

TEST_F(UiLuaMix, LuaToolAndDialog)
{
  startAll();
  input(0, 614);
  ui.run(300);
  luaState = INTERPRETER_PAUSED;
  alwaysOut(614, 614, 3000);
  luaState = INTERPRETER_RUNNING;
  alwaysOut(614, 614, 300);
}

// ---- Reload

TEST_F(UiLuaMix, ShortReload)
{
  startAll();
  input(0, 614);
  ui.run(300);
  ui.call([] { LUA_LOAD_MODEL_SCRIPTS(); });
  alwaysOut(614, 614, 1000);
}

TEST_F(UiLuaMix, ReloadOf600Ms)
{
  model.files = {"a", "slow"};
  startAll();
  input(0, 614);
  ui.run(1500);
  ui.call([] { LUA_LOAD_MODEL_SCRIPTS(); });
  bool lost = false;
  always(1500, [&] {
    lost |= out(VALUE_CH) == CONFIGURED;
    return out(HOLD_CH) == 614;
  });
  EXPECT_TRUE(lost);
  EXPECT_EQ(out(VALUE_CH), 614);
}

TEST_F(UiLuaMix, ReplacedByAScriptThatNeverEnds)
{
  startAll();
  for (const char* file : {"endini", "endrun"}) {
    SCOPED_TRACE(file);
    replace(0, "a");
    input(0, 614);
    fallback(0, 1, LUA_FALLBACK_VALUE, CONFIGURED);
    ui.run(2000);
    alwaysOut(614, 614, 10);
    replace(0, file);
    input(0, 614);
    fallback(0, 1, LUA_FALLBACK_VALUE, CONFIGURED);
    ui.run(1500);
    alwaysOut(0, CONFIGURED, 2000);
  }
}

TEST_F(UiLuaMix, AnotherScriptNeverEnds)
{
  startAll();
  input(0, 614);
  replace(1, "endrun");
  ui.run(1500);
  EXPECT_EQ(out(HOLD_CH), 614);
  EXPECT_EQ(out(OTHER_CH), 0);
  // The first one does not run again
  input(0, 300);
  alwaysOut(614, 614, 1000);
}

TEST_F(UiLuaMix, FunctionScriptNeverEnds)
{
  std::filesystem::create_directories(ui.dir() + "/SCRIPTS/FUNCTIONS");
  startAll();
  input(0, 614);
  ui.run(300);
  auto useFunction = [this](const char* init, const char* run) {
    std::ofstream(ui.dir() + "/SCRIPTS/FUNCTIONS/f.lua")
        << "return {init=function() " << init << " end, run=function() " << run
        << " end}";
    ui.call([] {
      CustomFunctionData& cfn = g_model.customFn[10];
      cfn = {};
      cfn.swtch = SWSRC_ON;
      cfn.func = FUNC_PLAY_SCRIPT;
      cfn.active = 1;
      strncpy(cfn.play.name, "f", sizeof(cfn.play.name));
      LUA_LOAD_MODEL_SCRIPTS();
    });
  };
  useFunction("", "while true do wait() end");
  alwaysOut(614, 614, 3000);
  // No mixer script runs before all scripts are loaded
  useFunction("while true do wait() end", "");
  ui.run(1600);
  alwaysOut(0, CONFIGURED, 1000);
}

// ---- Scripts that do not run

TEST_F(UiLuaMix, ErrorAndLoss)
{
  model.files = {"error"};
  startAll();
  EXPECT_EQ(uiBanner(), "");
  input(0, 614);
  ui.run(300);
  alwaysOut(0, 0, 500);
  cut = true;
  alwaysOut(0, 0, 2000);  // the lines stay off
}

TEST_F(UiLuaMix, MissingFileAndSyntaxError)
{
  for (const char* file : {"none", "syntax"}) {
    if (!mainState) {
      model.files = {file};
      startAll();
    } else {
      replace(0, file);
      fallback(0, 1, LUA_FALLBACK_VALUE, CONFIGURED);
      ui.run(1000);
    }
    // Off, not the fallback
    alwaysOut(0, 0, 500);
    sent.clear();
    ui.run(100);
    ASSERT_GE(countSent(MSG_LUAMIX_OUT), 1);
    for (auto& m : sent) {
      if (m.type != MSG_LUAMIX_OUT) continue;
      EXPECT_EQ(m.payload[0], 1);
      EXPECT_EQ(m.payload[2],
                file[0] == 'n' ? SCRIPT_NOFILE : SCRIPT_SYNTAX_ERROR);
      EXPECT_EQ(m.payload[3], MAX_SCRIPT_OUTPUTS);
    }
  }
}

TEST_F(UiLuaMix, LuaDisabled)
{
  startAll();
  input(0, 614);
  ui.run(300);
  luaState = INTERPRETER_PANIC;
  ui.run(100);
  alwaysOut(614, CONFIGURED, 2000);

  // Deleted, and Lua does not start again
  ui.call([] {
    memset(&g_model.scriptsData[0], 0, sizeof(ScriptData));
    memset(&scriptInputsOutputs[0], 0, sizeof(scriptInputsOutputs[0]));
    rtifUiLuaReplaced(0);
  });
  ui.run(100);
  alwaysOut(0, 0, 500);
  // Another file
  ui.call([] { strncpy(g_model.scriptsData[0].file, "b", 6); });
  fallback(0, 1, LUA_FALLBACK_VALUE, 99);
  ui.run(500);
  alwaysOut(0, 99, 500);
}

TEST_F(UiLuaMix, LuaDisabledAndAnotherModel)
{
  writeModel(SECOND, model);
  startAll();
  input(0, 614);
  ui.run(300);
  luaState = INTERPRETER_PANIC;
  ui.run(100);
  ui.call([] {
    selectModel(SECOND);
    luaState = INTERPRETER_PANIC;  // it does not start again
  });
  ASSERT_TRUE(ui.runUntil(2000, rtifUiMirrorOpen));
  ui.run(300);
  sent.clear();
  alwaysOut(0, CONFIGURED, 2000);
  EXPECT_EQ(countSent(MSG_LUAMIX_OUT), 0);
}

// ---- Models

// The scripts of the first model are in memory while the checklist is open
TEST_F(UiLuaMix, NothingOfTheOldModelDuringAChecklist)
{
  writeModel(SECOND, model);
  addChecklist(SECOND, "SECOND");
  startAll();
  input(0, 614);
  ui.run(300);
  load(SECOND, true);
  ASSERT_TRUE(ui.runUntil(3000, [] { return uiShows("Check this"); }));
  ASSERT_TRUE(ui.runUntil(2000, rtifUiMirrorOpen));
  ui.run(20);
  EXPECT_TRUE(rtHostOut.pulses);
  alwaysOut(0, CONFIGURED, 5000);
  EXPECT_TRUE(uiShows("Check this"));
  input(0, -300);
  press(KEY_EXIT);
  ui.run(1000);
  alwaysOut(-300, -300, 100);
}

TEST_F(UiLuaMix, NoTableOfTheOldModelAfterTheLoadHasBegun)
{
  writeModel(SECOND, model);
  startAll();
  input(0, 614);
  ui.run(300);
  sent.clear();
  ui.call([] { selectModel(SECOND); });
  const uint32_t loaded = ms;
  ASSERT_TRUE(ui.runUntil(2000, rtifUiMirrorOpen));
  ui.run(1000);
  bool isPushed = false, isOther = false;
  for (auto& m : sent) {
    isPushed |= m.type == MSG_SYNC_COMMIT;
    if (m.type != MSG_LUAMIX_OUT) continue;
    EXPECT_TRUE(isPushed || m.ms <= loaded);
    isOther |= isPushed;
  }
  EXPECT_TRUE(isOther);
  EXPECT_EQ(out(HOLD_CH), 0);
}

TEST_F(UiLuaMix, RefusedModelAndReturn)
{
  writeModel(SECOND, model);
  startAll();
  input(0, 614);
  ui.run(300);
  sent.clear();
  ui.call([] {
    selectModel(SECOND);
    g_model.moduleData[INTERNAL_MODULE].failsafeMode = 7;
  });
  ui.run(1500);
  const size_t start = sent.size();
  ui.run(1000);
  for (size_t i = start; i < sent.size(); i++)
    EXPECT_NE(sent[i].type, MSG_LUAMIX_OUT);
  ui.call([] { selectModel(FIRST); });
  ui.run(2500);
  input(0, 200);
  ui.run(500);
  alwaysOut(200, 200, 100);
}

TEST_F(UiLuaMix, LastScriptDeleted)
{
  startAll();
  input(0, 614);
  ui.run(300);
  sent.clear();
  replace(0, "");
  ui.run(1000);
  alwaysOut(0, 0, 1000);
  const Bytes empty = {0, 0};
  auto last = std::find_if(sent.rbegin(), sent.rend(), [](const Message& m) {
    return m.type == MSG_LUAMIX_OUT;
  });
  ASSERT_NE(last, sent.rend());
  EXPECT_EQ(last->payload, empty);
}

// ---- Loss of the link and of the RT

TEST_F(UiLuaMix, LinkLostAndBack)
{
  startAll();
  input(0, 614);
  ui.run(300);
  cut = true;
  ui.run(320);
  alwaysOut(614, CONFIGURED, 3000);
  cut = false;
  ASSERT_TRUE(ui.runUntil(3000, [] { return out(VALUE_CH) == 614; }));
  EXPECT_EQ(out(HOLD_CH), 614);
}

// The RT returns with another model: nothing before it runs the one of the UI
TEST_F(UiLuaMix, RtReturnsWithoutTheModel)
{
  startAll();
  input(0, 614);
  ui.run(300);
  sent.clear();
  restartRt();
  const size_t start = sent.size();
  ASSERT_TRUE(ui.runUntil(4000, rtifUiMirrorOpen));
  ui.run(1000);
  bool hasBegun = false, isPushed = false, hasTable = false;
  for (size_t i = start; i < sent.size(); i++) {
    hasBegun |=
        sent[i].type == MSG_SYNC_BEGIN && sent[i].payload[2] == TARGET_MODEL;
    isPushed |= hasBegun && sent[i].type == MSG_SYNC_COMMIT;
    if (sent[i].type != MSG_LUAMIX_OUT) continue;
    EXPECT_TRUE(isPushed);
    hasTable = true;
  }
  EXPECT_TRUE(hasTable);
  EXPECT_EQ(out(HOLD_CH), 614);
}

// ---- RF waits for a script that controls the throttle

struct UiLuaHold : public UiLuaMix {
  UiLuaHold()
  {
    model.mixes = {{THROTTLE_CH, "lua(0,0)"}, {HOLD_CH, "lua(0,0)"}};
    model.values = "";
  }

  static bool rf() { return rtHostOut.pulses; }

  void expectOff(uint32_t time = 2000)
  {
    always(time, [] { return !rf(); });
    EXPECT_EQ(rtHostOut.startupHold, HOLD_LUA);
    EXPECT_EQ(uiBanner(), LUA_BANNER);
    EXPECT_FALSE(uiWarns(STR_THROTTLE_UPPERCASE));
  }

  void pressSkipKeys()
  {
    for (int key = 0; key < MAX_KEYS; key++)
      if (TEST_SKIP_KEYS >> key & 1) simuSetKey(key, true);
    ui.run(100);
    for (int key = 0; key < MAX_KEYS; key++) simuSetKey(key, false);
  }

  // Without waiting for RF. The notice about the fallback has ended.
  void startOff()
  {
    boot();
    ASSERT_TRUE(ui.runUntil(20000, rtifUiMirrorOpen));
    always(5000, [] { return !rf(); });
    ASSERT_TRUE(ui.runUntil(5000, [] { return uiBanner() == LUA_BANNER; }));
  }
};

TEST_F(UiLuaHold, StartsWhenTheScriptRuns)
{
  boot();
  ASSERT_TRUE(ui.runUntil(20000, rf));
  EXPECT_EQ(rtHostOut.startupHold, 0);
  ui.run(4000);
  EXPECT_TRUE(rf());
  EXPECT_EQ(uiBanner(), "");
}

TEST_F(UiLuaHold, ScriptsThatDoNotRun)
{
  model.files = {"none"};
  startOff();
  expectOff();
  for (const char* file : {"endini", "endrun", "syntax"}) {
    SCOPED_TRACE(file);
    replace(0, file);
    ui.run(4000);
    expectOff();
  }
  replace(0, "");  // the banner stays without a script
  ui.run(1000);
  expectOff();
  replace(0, "a");
  EXPECT_TRUE(ui.runUntil(2000, rf));
}

TEST_F(UiLuaHold, KeysStartRf)
{
  model.files = {"none"};
  startOff();
  pressSkipKeys();
  EXPECT_TRUE(ui.runUntil(100, rf));
  ui.run(200);
  EXPECT_EQ(uiBanner(), "");
  EXPECT_EQ(out(THROTTLE_CH), -1024);  // the line of the script is off
}

TEST_F(UiLuaHold, EmptySlot)
{
  model.files = {};
  startOff();
  expectOff();
}

TEST_F(UiLuaHold, LuaDisabledBeforeTheFirstRun)
{
  model.files = {"a", "endini"};
  startOff();
  luaState = INTERPRETER_PANIC;
  ui.run(1000);
  expectOff();
  // Not even when the fallback is chosen now
  fallback(0, 0, LUA_FALLBACK_VALUE, 0);
  ui.run(1000);
  expectOff();
}

TEST_F(UiLuaHold, RaisedThrottle)
{
  uiAnalogs[THROTTLE_CH] = 2048;
  boot();
  ASSERT_TRUE(
      ui.runUntil(20000, [] { return uiWarns(STR_THROTTLE_UPPERCASE); }));
  ui.run(1000);
  EXPECT_TRUE(uiWarns(STR_THROTTLE_UPPERCASE));
  EXPECT_EQ(uiBanner(), "RF off: throttle");
  EXPECT_EQ(rtHostOut.startupHold, HOLD_THROTTLE | HOLD_LUA);
  uiAnalogs[THROTTLE_CH] = 0;
  EXPECT_TRUE(ui.runUntil(3000, rf));
  EXPECT_FALSE(uiWarns(STR_THROTTLE_UPPERCASE));
}

// The dialog names the script before the keys start RF without it
TEST_F(UiLuaHold, KeysDuringAnotherWarning)
{
  const char* script = "RF off: throttle script is not running";
  model.files = {"none"};
  startOff();
  uiAnalogs[THROTTLE_CH] = 2048;
  ASSERT_TRUE(
      ui.runUntil(2000, [] { return uiWarns(STR_THROTTLE_UPPERCASE); }));
  ui.run(500);
  EXPECT_TRUE(uiShowsLine(script));
  uiAnalogs[THROTTLE_CH] = 0;
  simuSetSwitch(0, 1);
  ASSERT_TRUE(ui.runUntil(2000, [] { return uiWarns(STR_SWITCHWARN); }));
  ui.run(500);
  EXPECT_TRUE(uiShowsLine(script));
  EXPECT_FALSE(rf());
  pressSkipKeys();
  EXPECT_TRUE(ui.runUntil(100, rf));
}

// Only the script uses the stick, and it is not loaded at the first push
struct UiLuaFirstImage : public UiLuaHold {
  void switchModel(bool withScriptBefore)
  {
    writeModel(SECOND, model);
    addChecklist(SECOND, "SECOND");
    // The stick is an input of the script, not a source of the channel
    const std::string path = ui.dir() + "/MODELS/" + SECOND;
    std::stringstream old;
    old << std::ifstream(path).rdbuf();
    std::string text = old.str();
    const std::string stick = "\"I2\"", file = "      file: a\n";
    ASSERT_NE(text.find(stick), std::string::npos);
    text.replace(text.find(stick), stick.size(), "\"I9\"");
    text.insert(text.find(file) + file.size(),
                "      inputs:\n         1:\n            u:\n"
                "               value: " +
                    std::to_string(MIXSRC_FIRST_STICK + THROTTLE_CH) + "\n");
    std::ofstream(path) << text;
    if (!withScriptBefore) model.files = {};
    model.mixes = {{HOLD_CH, "lua(0,0)"}};
    startAll();
    ASSERT_TRUE(rf());
    input(0, 700);
    ui.run(300);

    sent.clear();
    load(SECOND, true);
    ASSERT_TRUE(ui.runUntil(3000, [] { return uiShows("Check this"); }));
    ASSERT_TRUE(ui.runUntil(1000, [] { return !rf(); }));
    ui.run(300);
    expectOff(5000);
    const int pushes = countSent(MSG_SYNC_BEGIN);
    EXPECT_GE(pushes, 1);
    press(KEY_EXIT);
    EXPECT_TRUE(ui.runUntil(2000, rf));
    ui.run(1000);
    EXPECT_EQ(countSent(MSG_SYNC_BEGIN), pushes);
  }
};

TEST_F(UiLuaFirstImage, WithAScriptBefore) { switchModel(true); }
TEST_F(UiLuaFirstImage, WithoutAScriptBefore) { switchModel(false); }

// ---- The page of a script

struct UiLuaPage : public UiLuaMix {
  static constexpr char USED_HOLD[] =
      "Used for throttle: set the value for idle";
  static constexpr char USED_VALUE[] =
      "Used for throttle: this value must be idle";

  struct ScriptsPage : public ModelMixerScriptsPage {
    ScriptsPage() :
        ModelMixerScriptsPage(
            {ICON_MODEL_LUA_SCRIPTS, STR_DEF(STR_NAME), STR_DEF(STR_NAME)})
    {
    }
    using ModelMixerScriptsPage::editLine;
  };

  void openEdit(int slot)
  {
    ui.call([=] {
      auto window = new Window(MainWindow::instance(), {0, 0, LCD_W, LCD_H});
      (new ScriptsPage())->editLine(window, slot);
    });
    ui.run(300);
  }

  template <class Field>
  static void set(const char* shown, int value)
  {
    lv_obj_t* button = uiButton(shown);
    ASSERT_NE(button, nullptr) << shown;
    ((Field*)lv_obj_get_user_data(button))->setValue(value);
  }

  // Without the UI
  void expectFallback(int value)
  {
    cut = true;
    ui.run(400);
    EXPECT_EQ(out(HOLD_CH), value);
    cut = false;
    ASSERT_TRUE(ui.runUntil(3000, rtifUiMirrorOpen));
    ui.run(1000);
  }
};

TEST_F(UiLuaPage, SetSaveAndLoad)
{
  model.values = "";
  startAll();
  input(0, 614);
  storageDirty(EE_MODEL);
  ui.run(300);
  openEdit(0);
  EXPECT_FALSE(uiShows("0.0%"));
  EXPECT_FALSE(uiShows(USED_HOLD));
  ui.call([] { set<Choice>("Hold", LUA_FALLBACK_VALUE); });
  ui.run(100);
  EXPECT_TRUE(uiShows("0.0%"));
  ui.call([] { set<NumberEdit>("0.0%", -500); });
  ui.run(1000);
  const LuaFallbackData& data = g_model.splitExt.scripts[0].outputs[0];
  EXPECT_EQ(data.mode, LUA_FALLBACK_VALUE);
  EXPECT_EQ(data.value, -512);
  expectSameImages();
  expectFallback(-512);

  ui.call([] { selectModel(SECOND); });
  ui.run(1000);
  EXPECT_EQ(data.mode, LUA_FALLBACK_HOLD);
  ui.call([] { selectModel(FIRST); });
  ui.run(2500);
  EXPECT_EQ(data.mode, LUA_FALLBACK_VALUE);
  EXPECT_EQ(data.value, -512);
  expectSameImages();
  expectFallback(-512);
}

TEST_F(UiLuaPage, LimitsOfTheValue)
{
  model.values = "0";
  startAll();
  openEdit(0);
  LuaFallbackData& data = g_model.splitExt.scripts[0].outputs[0];
  for (int value : {1000, -1000}) {
    ui.call([=] {
      char text[16];
      snprintf(text, sizeof(text), "%d.0%%",
               calcRESXto1000(g_model.splitExt.scripts[0].outputs[0].value) /
                   10);
      set<NumberEdit>(text, value);
    });
    ui.run(100);
    EXPECT_EQ(data.value, value > 0 ? RESX : -RESX);
  }
}

TEST_F(UiLuaPage, AnotherFileAndDelete)
{
  startAll();
  LuaFallbackData& data = g_model.splitExt.scripts[0].outputs[1];
  ASSERT_EQ(data.value, CONFIGURED);
  openEdit(0);
  ui.call([] {
    lv_obj_t* button = uiButton("a");
    ASSERT_NE(button, nullptr);
    ((FileChoice*)lv_obj_get_user_data(button))->onClicked();
  });
  ui.run(300);
  simuRotaryEncoderEvent(1);  // from "a" to "b"
  ui.run(100);
  press(KEY_ENTER);
  ui.run(1500);
  EXPECT_STREQ(std::string(g_model.scriptsData[0].file, 1).c_str(), "b");
  EXPECT_EQ(data.value, 0);
  EXPECT_EQ(data.mode, LUA_FALLBACK_HOLD);
  expectSameImages();

  fallback(0, 1, LUA_FALLBACK_VALUE, CONFIGURED);
  storageDirty(EE_MODEL);
  press(KEY_EXIT);  // back to the list of the scripts
  ui.call([] {
    lv_obj_t* button = uiButton("LUA1");
    ASSERT_NE(button, nullptr);
    ((Button*)lv_obj_get_user_data(button))->onClicked();
  });
  ui.run(300);
  simuRotaryEncoderEvent(1);  // from "Edit" to "Delete"
  ui.run(100);
  press(KEY_ENTER);
  ui.run(1500);
  EXPECT_EQ(g_model.scriptsData[0].file[0], 0);
  EXPECT_EQ(data.value, 0);
  EXPECT_EQ(data.mode, LUA_FALLBACK_HOLD);
  expectSameImages();
  alwaysOut(0, 0, 100);
}

TEST_F(UiLuaPage, UsedForTheThrottle)
{
  model.mixes = {{THROTTLE_CH, "lua(0,0)"}};
  model.values = "";
  startAll();
  openEdit(0);
  EXPECT_TRUE(uiShows(USED_HOLD));
  ui.call([] { set<Choice>("Hold", LUA_FALLBACK_VALUE); });
  ui.run(100);
  EXPECT_FALSE(uiShows(USED_HOLD));
  EXPECT_TRUE(uiShows(USED_VALUE));
}

// The user edits an input of the script on the same page
TEST_F(UiLuaPage, InputBecomesTheThrottle)
{
  model.values = "";
  startAll();
  openEdit(0);
  EXPECT_FALSE(uiShows(USED_HOLD));
  ScriptData& script = g_model.scriptsData[0];
  const uint16_t before = script.inputs[1].source;
  script.inputs[1].source = MIXSRC_FIRST_STICK + THROTTLE_CH;
  ui.run(100);
  EXPECT_TRUE(uiShows(USED_HOLD));
  script.inputs[1].source = before;
  ui.run(100);
  EXPECT_FALSE(uiShows(USED_HOLD));
}

// ---- The notice about the throttle

struct UiLuaNotice : public UiLuaMix {
  static constexpr char NOTICE[] =
      "LUA1: set idle as fallback for the throttle";

  UiLuaNotice()
  {
    model.mixes = {{THROTTLE_CH, "lua(0,0)"}};
    model.values = "";
  }

  // Counts the notices that appear
  int notices(uint32_t time, const char* text = NOTICE)
  {
    int count = 0;
    std::string last;
    while (time--) {
      ui.step();
      const std::string banner = uiBanner();
      count += banner == text && banner != last;
      last = banner;
    }
    return count;
  }

  void startAndWait()
  {
    boot();
    ASSERT_TRUE(ui.runUntil(20000, simuIsBootComplete));
  }
};

TEST_F(UiLuaNotice, OnceAfterTheLoadAndAfterAChange)
{
  startAndWait();
  EXPECT_EQ(notices(10000), 1);
  // Not at another edit
  ui.call([] {
    g_model.mixData[0].weight = 90;
    storageDirty(EE_MODEL);
  });
  EXPECT_EQ(notices(5000), 0);
  // The user chooses a value, also 0, and returns to HOLD
  fallback(0, 0, LUA_FALLBACK_VALUE);
  EXPECT_EQ(notices(5000), 0);
  fallback(0, 0, LUA_FALLBACK_HOLD);
  EXPECT_EQ(notices(8000), 1);
  // A reload of the scripts is not a load of the model
  ui.call([] { LUA_LOAD_MODEL_SCRIPTS(); });
  EXPECT_EQ(notices(5000), 0);
  ui.call([] { selectModel(FIRST); });
  EXPECT_EQ(notices(8000), 1);
}

TEST_F(UiLuaNotice, NotWithAValue)
{
  model.values = "0";
  startAndWait();
  EXPECT_EQ(notices(8000), 0);
}

TEST_F(UiLuaNotice, NotForAnotherChannel)
{
  model.mixes = {{HOLD_CH, "lua(0,0)"}};
  startAndWait();
  EXPECT_EQ(notices(8000), 0);
}

TEST_F(UiLuaNotice, NotForAnEmptySlot)
{
  model.files = {};
  startAndWait();
  EXPECT_EQ(notices(8000), 0);
}

TEST_F(UiLuaNotice, TwoScripts)
{
  model.mixes = {{THROTTLE_CH, "lua(0,0)"}, {THROTTLE_CH, "lua(1,0)"}};
  model.files = {"a", "b"};
  startAndWait();
  int first = 0, second = 0;
  std::string last;
  for (int i = 0; i < 12000; i++) {
    ui.step();
    const std::string banner = uiBanner();
    if (banner != last && banner == NOTICE) first++;
    if (banner != last &&
        banner == "LUA2: set idle as fallback for the throttle") {
      EXPECT_EQ(first, 1);
      second++;
    }
    last = banner;
  }
  EXPECT_EQ(first, 1);
  EXPECT_EQ(second, 1);
}

// ---- Loss of single frames

// 10 % of the frames get lost in both directions. The outputs may use the
// fallback and the switch may be off at most once by chance.
TEST_F(UiLuaMix, LostFrames)
{
  startAll();
  input(0, 614);
  ui.run(300);
  std::mt19937 random(1);
  lossy = [&random] { return random() % 10 == 0; };
  int losses = 0, switchOffs = 0;
  bool wasLost = false, wasOn = true;
  for (int i = 0; i < 60000; i++) {
    ui.step();
    const bool lost = out(VALUE_CH) == CONFIGURED;
    losses += lost && !wasLost;
    wasLost = lost;
    switchOffs += wasOn && !rtHostOut.uiLink;
    wasOn = rtHostOut.uiLink;
    ASSERT_EQ(out(HOLD_CH), 614);
  }
  EXPECT_LE(losses, 1);
  EXPECT_LE(switchOffs, 1);
}

// ---- The switch for the link

TEST_F(UiLuaMix, LinkSwitchInMixerLines)
{
  startAll();
  ui.call([this] {
    addMix(8, MIXSRC_MAX);
    addMix(9, MIXSRC_MAX);
    for (MixData& mix : g_model.mixData) {
      if (mix.destCh == 8) mix.swtch = SWSRC_UI_LINK;
      if (mix.destCh == 9) mix.swtch = -SWSRC_UI_LINK;
    }
  });
  ui.run(500);
  auto isOn = [](bool on) {
    return out(8) == (on ? 1024 : 0) && out(9) == (on ? 0 : 1024);
  };
  EXPECT_TRUE(isOn(true));
  const uint32_t start = ms;
  cut = true;
  ASSERT_TRUE(ui.runUntil(1000, [&] { return isOn(false); }));
  EXPECT_GE(ms - start, 250u);
  EXPECT_LE(ms - start, 360u);
  ui.run(200);
  cut = false;
  const uint32_t back = ms;
  ASSERT_TRUE(ui.runUntil(3000, [&] { return isOn(true); }));
  EXPECT_GE(ms - back, 1000u);
}

// ---- The same as on a radio without a split

// Each input of the script is a source: a stick, a switch and a global variable
struct UiCompareLua : public UiCompare {
  static constexpr int STICK_CH = 4, SWITCH_CH = 5, GVAR_CH = 6;
  static constexpr uint32_t MAX_DELAY_MS = 100;  // two cycles of the scripts

  UiCompareLua()
  {
    std::filesystem::create_directories(ui.dir() + "/SCRIPTS/MIXES");
    std::ofstream(ui.dir() + "/SCRIPTS/MIXES/source.lua")
        << "return {input={{'a', SOURCE}, {'b', SOURCE}, {'c', SOURCE}},\n"
           "output={'x', 'y', 'z'}, run=function(a, b, c)\n"
           "return a, a / 2 + b / 4, c * 5 end}\n";
    const std::string path = ui.dir() + "/MODELS/" + FIRST;
    std::stringstream old;
    old << std::ifstream(path).rdbuf();
    std::string text = old.str(), lines;
    for (int i = 0; i < 3; i++)
      lines += " -\n   destCh: " + std::to_string(STICK_CH + i) +
               "\n   srcRaw: \"lua(0," + std::to_string(i) +
               ")\"\n   weight: 100\n";
    text.insert(text.find("expoData:"), lines);
    text += "scriptsData:\n   0:\n      file: source\n      inputs:\n";
    const int sources[] = {MIXSRC_FIRST_STICK, MIXSRC_FIRST_SWITCH,
                           MIXSRC_FIRST_GVAR};
    for (int i = 0; i < 3; i++)
      text += "         " + std::to_string(i) +
              ":\n            u:\n               value: " +
              std::to_string(sources[i]) + "\n";
    std::ofstream(path) << text;
  }

  // From MAX_DELAY_MS after a change of the inputs on, all is equal
  void expectEqualSoon()
  {
    const uint32_t start = ms;
    uint32_t delay = 0;
    while (ms - start < 400) {
      ui.step();
      if (!differences(rtHostOut, reference.out).empty()) delay = ms - start;
    }
    EXPECT_LE(delay, MAX_DELAY_MS) << differences(rtHostOut, reference.out);
    maxDelay = std::max(maxDelay, delay);
  }

  uint32_t maxDelay = 0;
};

TEST_F(UiCompareLua, OutputsOfAScript)
{
  ASSERT_NO_FATAL_FAILURE(startBoth());
  ui.run(1000);
  callBoth(testCall(TestCall::RESTART));
  ui.run(500);
  std::mt19937 random(1);
  int16_t before[3] = {};
  int changes[3] = {};
  for (int i = 0; i < 60; i++) {
    SCOPED_TRACE(i);
    ui.run(random() % 50);  // any phase of the cycles
    if (i % 3 == 0) in.analogs[0] = random() % 4096;
    if (i % 3 == 1) in.switches[0] = 2 - in.switches[0];
    if (i % 3 == 2)
      edit([&] {
        g_model.flightModeData[0].gvars[0] = (int)(random() % 201) - 100;
      });
    applyInputs();
    expectEqualSoon();
    for (int j = 0; j < 3; j++) {
      const int16_t value = reference.out.channels[STICK_CH + j];
      changes[j] += value != before[j];
      before[j] = value;
    }
  }
  for (int count : changes) EXPECT_GE(count, 15);
  printf("largest delay: %u ms\n", maxDelay);
}
