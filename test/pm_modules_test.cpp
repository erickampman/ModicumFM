// pm_modules_test — brings up the small utility modules off Apple.
// PitchConverter is tested functionally (MIDI note → pitch output). Combine/Final need
// inputs wired (via Voice), so here they are checked to compile + run + produce finite output;
// their signal behaviour is exercised end-to-end once the voice engine lands.

#include "CCConverterModule.hpp"
#include "ChannelPressureModule.hpp"
#include "CombineModule.hpp"
#include "FinalModule.hpp"
#include "Module.hpp"
#include "PitchConverter.hpp"
#include "PitchConverterModule.hpp"
#include "SlewModule.hpp"
#include "pm_midi.h"
#include "pm_param_data.h"
#include "pm_params.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>

static int g_fails = 0;
#define CHECK(cond, msg)                                                                           \
   do {                                                                                            \
      if (!(cond)) {                                                                               \
         std::printf("FAIL: %s\n", (msg));                                                         \
         ++g_fails;                                                                                \
      }                                                                                            \
   } while (0)

// A stand-in upstream module: its output is whatever the test wrote there.
static const KPBuffPair* passThrough(uint64_t, uint32_t, Module* m) { return &m->output; }

static bool finiteBuf(const float* b, uint32_t n) {
   for (uint32_t i = 0; i < n; ++i)
      if (!std::isfinite(b[i]))
         return false;
   return true;
}

int main() {
   const double sr = 48000.0;
   const uint32_t N = 512;

   // --- PitchConverter: MIDI note → pitch (1/octave). Functional. ---
   {
      const AUParameterAddress id =
         MODULE_PARAM_ADDRESS(ModuleParamKindPitchConverter, ModuleInstance1, 0);
      Module m(id, sr, N, &pitchConverterModuleConstantsGroup, InitPitchConverter,
               DeinitPitchConverter, ProcessPitchConverter, MIDIPitchConverter);
      m.addParams(&pitchConverterModuleConstantsGroup);
      PitchConverter pc(440.0);
      m.setPitchConverter(&pc);

      MIDIPitchConverter(pm::makeNoteOn(81, 0x8000), &m); // A5 = one octave above A4
      ProcessPitchConverter(1, N, &m);
      CHECK(std::fabs(m.output.first->data[0] - 1.0f) < 1e-4f, "PitchConverter A5 → pitch 1.0");

      MIDIPitchConverter(pm::makeNoteOn(69, 0x8000), &m); // A4 = reference
      ProcessPitchConverter(2, N, &m);
      CHECK(std::fabs(m.output.first->data[0] - 0.0f) < 1e-4f, "PitchConverter A4 → pitch 0.0");
   }

   // --- Combine (VCA): compiles + runs; Multiply type + level 1.0 from defaults. ---
   {
      const AUParameterAddress id = MODULE_PARAM_ADDRESS(ModuleParamKindCombine, ModuleInstance1, 0);
      Module m(id, sr, N, &combineConstantsGroup, nullptr, nullptr, ProcessCombineModule);
      m.addParams(&combineConstantsGroup);
      CHECK(m.getParamValueAsInt(CombineParamItemType) == ParamItemCombineType_Multiply,
            "Combine defaults to Multiply");
      ProcessCombineModule(1, N, &m);
      CHECK(finiteBuf(m.output.first->data, N), "Combine runs, finite output");
   }

   // --- Final (output stage): compiles + runs. ---
   {
      const AUParameterAddress id =
         MODULE_PARAM_ADDRESS(ModuleParamKindFinalOutput, ModuleInstance1, 0);
      Module m(id, sr, N, &finalConstantsGroup, InitFinalModule, DeinitFinalModule,
               ProcessFinalModule);
      m.addParams(&finalConstantsGroup);
      ProcessFinalModule(1, N, &m);
      CHECK(finiteBuf(m.output.first->data, N), "Final runs, finite output");
   }

   // --- ChannelPressure: released notes (MPE §3.3.3). Under MPE a released note keeps its member
   // channel's pressure and still follows the master's; with MPE off channel pressure moves it. ---
   {
      const AUParameterAddress id =
         MODULE_PARAM_ADDRESS(ModuleParamKindChannelPressure, ModuleInstance1, 0);
      auto valueAfter = [&](bool mpe, std::initializer_list<pm::UmpMessage> beforeRelease,
                            std::initializer_list<pm::UmpMessage> afterRelease) {
         Module m(id, sr, N, &channelPressureConstantsGroup, InitChannelPressure,
                  DeinitChannelPressure, ProcessChannelPressure, MIDIChannelPressure);
         m.addParams(&channelPressureConstantsGroup);
         m.params[ChannelPressureParamItemMPE - 1] = mpe ? 1.0f : 0.0f;
         uint64_t call = 1;
         for (const auto& msg : beforeRelease) MIDIChannelPressure(msg, &m);
         ProcessChannelPressure(call++, N, &m);
         m.noteReleased = true;   // as Voice::syncNoteReleased sets it after the note-off
         for (const auto& msg : afterRelease) MIDIChannelPressure(msg, &m);
         ProcessChannelPressure(call++, N, &m);   // N samples outlast the 2 ms ramp
         const float v = m.output.first->data[N - 1];
         DeinitChannelPressure(&m);
         return v;
      };
      const pm::UmpMessage memberOn   = pm::fromMidi1Bytes(0x91, 60, 100);
      const pm::UmpMessage memberHalf = pm::fromMidi1Bytes(0xD1, 64, 0);
      const pm::UmpMessage memberZero = pm::fromMidi1Bytes(0xD1, 0, 0);
      const pm::UmpMessage masterMore = pm::fromMidi1Bytes(0xD0, 96, 0);

      const float kept = valueAfter(true, {memberOn, memberHalf}, {memberZero});
      std::printf("ChannelPressure: MPE member pressure after release %.3f\n", kept);
      CHECK(std::fabs(kept - 0.5f) < 0.01f, "MPE: a released note keeps its member pressure");
      const float master = valueAfter(true, {memberOn, memberHalf}, {memberZero, masterMore});
      CHECK(std::fabs(master - 0.75f) < 0.01f, "MPE: the master channel's pressure still reaches a released note");
      const float off = valueAfter(false, {pm::fromMidi1Bytes(0x90, 60, 100), pm::fromMidi1Bytes(0xD0, 64, 0)},
                                   {pm::fromMidi1Bytes(0xD0, 0, 0)});
      CHECK(std::fabs(off) < 0.01f, "MPE off: channel pressure still moves a releasing note");
   }

   // --- CCConverter as the Timbre source (CC74, Per Note): the same release rule under MPE. ---
   {
      const AUParameterAddress id =
         MODULE_PARAM_ADDRESS(ModuleParamKindControlChangeConverter, ModuleInstance1, 0);
      Module m(id, sr, N, &ccConverterConstantsGroup, InitCCConverter, DeinitCCConverter,
               ProcessCCConverter, MIDICCConverter);
      m.addParams(&ccConverterConstantsGroup);
      m.params[CCParamItemNumber - 1]  = 74.0f;
      m.params[CCParamItemPerNote - 1] = 1.0f;
      m.params[CCParamItemMPE - 1]     = 1.0f;
      MIDICCConverter(pm::fromMidi1Bytes(0xB1, 74, 64), &m);
      MIDICCConverter(pm::fromMidi1Bytes(0x91, 60, 100), &m);
      ProcessCCConverter(1, N, &m);
      CHECK(std::fabs(m.output.first->data[N - 1] - 0.5f) < 0.01f, "Timbre: CC74 64 on the note's channel reads 0.5");
      m.noteReleased = true;
      MIDICCConverter(pm::fromMidi1Bytes(0xB1, 74, 0), &m);
      ProcessCCConverter(2, N, &m);
      CHECK(std::fabs(m.output.first->data[N - 1] - 0.5f) < 0.01f, "Timbre (MPE): a released note keeps its member CC74");
      MIDICCConverter(pm::fromMidi1Bytes(0xB0, 74, 127), &m);
      ProcessCCConverter(3, N, &m);
      CHECK(std::fabs(m.output.first->data[N - 1] - 1.0f) < 0.01f, "Timbre (MPE): the master channel's CC74 still applies");
      DeinitCCConverter(&m);
   }

   // --- Slew (glide): a non-finite pitch isn't kept, with the glide off or on a note's snap. ---
   for (const float bad : { std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
                            -std::numeric_limits<float>::infinity() })
      for (const bool snapping : { false, true }) {
         const AUParameterAddress id = MODULE_PARAM_ADDRESS(ModuleParamKindSlew, ModuleInstance1, 0);
         Module src(id, sr, N, nullptr, nullptr, nullptr, passThrough);
         Module m(id, sr, N, &slewModuleConstantsGroup, InitSlewModule, DeinitSlewModule,
                  ProcessSlewModule, MIDISlewModule, nullptr, ResetSlewModule);
         m.addParams(&slewModuleConstantsGroup);
         m.inputs[SlewParamItemInput].buffer   = &src.output;
         m.inputs[SlewParamItemInput].upstream = &src;
         auto run = [&](uint64_t call, float glide, float pitch) {
            m.params[SlewParamItemRise - 1] = m.params[SlewParamItemFall - 1] = glide;
            std::fill_n(src.output.first->data, N, pitch);
            std::fill_n(src.output.second->data, N, pitch);
            ProcessSlewModule(call, N, &m);
         };
         if (snapping) MIDISlewModule(pm::makeNoteOn(69, 0x8000), &m);   // the first note snaps
         run(1, snapping ? 0.05f : 0.0f, bad);
         bool finite = true;
         for (uint64_t call = 2; call < 20; ++call) {                    // 0.2 s: four octaves' worth
            run(call, 0.05f, 0.5f);
            finite = finite && finiteBuf(m.output.first->data, N) && finiteBuf(m.output.second->data, N);
            if (snapping && call == 2)
               CHECK(m.output.first->data[0] == 0.5f, "Slew: the snap waits for a real pitch");
         }
         CHECK(finite, "Slew: finite again as soon as its input is");
         CHECK(m.output.first->data[N - 1] == 0.5f && m.output.second->data[N - 1] == 0.5f,
               "Slew: glides to the pitch after a non-finite input");
      }

   if (g_fails == 0)
      std::printf("ALL PASS\n");
   return g_fails ? 1 : 0;
}
