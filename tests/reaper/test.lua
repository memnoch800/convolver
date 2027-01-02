-- Runs inside REAPER (see run.sh). Renders a few projects with the plugin and
-- writes what it saw to result.txt; measure.py judges both.
local R = reaper
local dir = os.getenv("KC_REAPER_OUT")
local sep = dir:find("\\") and "\\" or "/"
local f = io.open(dir .. sep .. "result.txt", "w")
local function say(k, v) f:write(k .. "=" .. tostring(v) .. "\n") f:flush() end
local LEN = 8

local function render(name)
  R.GetSetProjectInfo_String(0, "RENDER_FILE", dir, true)
  R.GetSetProjectInfo_String(0, "RENDER_PATTERN", name, true)
  R.GetSetProjectInfo_String(0, "RENDER_FORMAT", "ZXZhdyAAAA==", true) -- WAV, 32 bit float
  R.GetSetProjectInfo(0, "RENDER_SRATE", 48000, true)
  R.GetSetProjectInfo(0, "RENDER_CHANNELS", 2, true)
  R.GetSetProjectInfo(0, "RENDER_BOUNDSFLAG", 0, true)
  R.GetSetProjectInfo(0, "RENDER_STARTPOS", 0, true)
  R.GetSetProjectInfo(0, "RENDER_ENDPOS", LEN, true)
  R.Main_OnCommand(42230, 0) -- render with these settings, close the window when done
end

local function param(t, name)
  for i = 0, R.TrackFX_GetNumParams(t, 0) - 1 do
    local _, n = R.TrackFX_GetParamName(t, 0, i)
    if n == name then return i end
  end
  say("missing", name)
  return 0
end
local function set(t, name, v) R.TrackFX_SetParamNormalized(t, 0, param(t, name), v) end
local function get(t, name) return R.TrackFX_GetParamNormalized(t, 0, param(t, name)) end

local function main()
  say("reaper", R.GetAppVersion())
  say("project_rate", R.GetSetProjectInfo(0, "PROJECT_SRATE", 0, false))
  R.GetSetProjectInfo(0, "PROJECT_SRATE", 48000, true) -- else REAPER resamples after the plugin
  R.GetSetProjectInfo(0, "PROJECT_SRATE_USE", 1, true)
  R.InsertTrackAtIndex(0, true)
  local t = R.GetTrack(0, 0)
  local it = R.AddMediaItemToTrack(t)
  local take = R.AddTakeToMediaItem(it)
  R.SetMediaItemTake_Source(take, R.PCM_Source_CreateFromFile(dir .. sep .. "tone.wav"))
  R.SetMediaItemInfo_Value(it, "D_LENGTH", LEN)
  local fx = R.TrackFX_AddByName(t, "K-space Convolver", false, -1)
  say("plugin", fx)
  if fx < 0 then return end
  say("file", ({ R.TrackFX_GetNamedConfigParm(t, 0, "fx_ident") })[2])
  say("latency", ({ R.TrackFX_GetNamedConfigParm(t, 0, "pdc") })[2])
  set(t, "Dry", 0) set(t, "Wet", 0.5) set(t, "Output", 0.35)
  render("plain")

  -- A pedal's knob, drawn as a square wave: the reverb's gain.
  local e = R.GetFXEnvelope(t, 0, param(t, "Pedal 1 knob 1"), true)
  for i = 0, 3 do R.InsertEnvelopePoint(e, i * 2, i % 2 == 0 and 0.5 or 0.1, 1, 0, false, true) end
  R.Envelope_SortPoints(e)
  set(t, "Macro 3", 0.25)
  render("auto")
  say("macro_before", get(t, "Macro 3"))
  local saved = dir .. sep .. "saved.rpp"
  R.Main_SaveProjectEx(0, saved, 0)
  R.Main_openProject("noprompt:" .. saved)
  t = R.GetTrack(0, 0)
  say("macro_after", get(t, "Macro 3"))
  say("dry_after", get(t, "Dry"))
  render("reopened")

  -- As loud as it goes: the limiter holds it.
  set(t, "Dry", 1) set(t, "Wet", 1) set(t, "Output", 1)
  render("loud")

  -- Optionally a project from an older version, to compare with its old render.
  local old = os.getenv("KC_OLD_PROJECT")
  if old and old ~= "" then
    R.Main_openProject("noprompt:" .. old)
    render("old_project")
  end
  say("done", 1)
end
local ok, err = pcall(main)
if not ok then say("error", err) end
f:close()
R.Main_OnCommand(40026, 0) -- save, so that quitting does not ask
R.Main_OnCommand(40004, 0) -- quit
