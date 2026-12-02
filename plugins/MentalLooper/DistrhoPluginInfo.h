/*
 * Mental Looper — DPF plugin info header.
 *
 * Single source of truth for the plugin's LV2 identity. Change every
 * `mental-looper` string here AND the matching values in the top-level
 * Makefile (PLUGIN, BRAND, LABEL, PLUGIN_URI_BASE) when forking.
 *
 * BETA build: pass -DMENTAL_LOOPER_BETA on the command line (top-level
 * Makefile does this when BETA=1) to get a side-by-side build with a
 * distinct LV2 URI, bundle name, label, and DPF unique-id — installs
 * alongside the stable plugin for A/B testing.
 */

#ifndef DISTRHO_PLUGIN_INFO_H_INCLUDED
#define DISTRHO_PLUGIN_INFO_H_INCLUDED

#ifdef MENTAL_LOOPER_BETA
#define DISTRHO_PLUGIN_BRAND   "Stefan"
#define DISTRHO_PLUGIN_NAME    "Mental Looper (Beta)"
#define DISTRHO_PLUGIN_URI     "http://mental-looper.local/plugins/mental-looper-beta"
#define DISTRHO_PLUGIN_CLAP_ID "local.mental-looper.mental-looper-beta"
// 4-char identifiers — must be unique within your set of plugins. DPF
// packs them into 32-bit ints (d_cconst). The beta gets distinct codes
// so DAWs / hosts don't confuse it with the stable plugin's state.
#define DISTRHO_PLUGIN_BRAND_ID  MeLB
#define DISTRHO_PLUGIN_UNIQUE_ID dMeB
#else
#define DISTRHO_PLUGIN_BRAND   "Stefan"
#define DISTRHO_PLUGIN_NAME    "Mental Looper"
#define DISTRHO_PLUGIN_URI     "http://mental-looper.local/plugins/mental-looper"
#define DISTRHO_PLUGIN_CLAP_ID "local.mental-looper.mental-looper"
#define DISTRHO_PLUGIN_BRAND_ID  MeLo
#define DISTRHO_PLUGIN_UNIQUE_ID dMeL
#endif

// Real project homepage — hosts surface it (MOD's info dialog links its
// "See online" button here). The LV2 URI above is just an identifier, not
// a web page; returning it gives users a dead link. Change when forking.
#define PLUGIN_HOMEPAGE "https://github.com/stefdoerr/mental-looper"

// LV2 plugin class -> the "Category" shown in MOD's plugin info / store.
// Without it the plugin shows "Category: None". Pick the class matching
// your effect: lv2:DelayPlugin, lv2:DistortionPlugin, lv2:DynamicsPlugin,
// lv2:FilterPlugin, lv2:ModulatorPlugin, lv2:ReverbPlugin,
// lv2:SimulatorPlugin, lv2:SpatialPlugin, lv2:SpectralPlugin,
// lv2:GeneratorPlugin, ... (mod-ui maps these to its category names).
#define DISTRHO_PLUGIN_LV2_CATEGORY   "lv2:UtilityPlugin"

// Feature flags. Adjust as your plugin grows.
#define DISTRHO_PLUGIN_HAS_UI         0    // 0 = no native UI; modgui supplies the GUI on MOD
#define DISTRHO_PLUGIN_IS_RT_SAFE     1    // 1 = no allocs / locks / I/O in run()
#define DISTRHO_PLUGIN_NUM_INPUTS     2    // left and right inputs (an unwired right input: as mono)
#define DISTRHO_PLUGIN_NUM_OUTPUTS    3    // the loops (left, right), then the click

#define DISTRHO_PLUGIN_WANT_PROGRAMS                          0
#define DISTRHO_PLUGIN_WANT_STATE                             0
// MOD's transport (tempo, bar position, play/stop) for Sync. Adds DPF's
// lv2_events_in port between the audio ports and the parameters.
#define DISTRHO_PLUGIN_WANT_TIMEPOS                           1
// Enables requestParameterValueChange() — used when the DSP needs to
// echo parameter changes back to the host (e.g. for derived ports
// recomputed from other ports).
#define DISTRHO_PLUGIN_WANT_PARAMETER_VALUE_CHANGE_REQUEST    1
// From patches/dpf-lv2-hooks.patch: the plugin answers LV2 extension_data()
// (MOD HMI + aLabs widget notifications) via d_lv2PluginExtensionData().
#define DISTRHO_PLUGIN_WANT_LV2_EXTENSION_DATA                1
// Also from the patch: an lv2_events_out port (right after lv2_events_in) the plugin writes the face's patch:Set
// messages to via d_lv2PluginWriteEvents(). mod-host sizes its patch-message ring from the port's rsz:minimumSize.
#define DISTRHO_PLUGIN_WANT_LV2_PATCH_OUTPUT                  1
#define DISTRHO_PLUGIN_MINIMUM_BUFFER_SIZE                    131072

#endif // DISTRHO_PLUGIN_INFO_H_INCLUDED
