#pragma once
// The Training add-on: what train.py needs on a PC without Python. python.org's embeddable Python, the wheels of
// PyTorch (CUDA) and its dependencies, and FFmpeg's ffmpeg.exe/ffprobe.exe, each downloaded from its own server,
// checked against a SHA-256 fixed in this source and unpacked (wheels are zips: no pip, nothing runs) into
// training_addon_dir(). Only people who train their own Pixel Flow need it.
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "addon.h"

extern const Addon TRAINING_ADDON;
// Raise whenever any pin changes: an installed add-on with another number is offered as an update.
inline constexpr int TRAINING_ADDON_VERSION = 1;
int training_addon_installed();  // 0: none, 1: current, 2: outdated (another TRAINING_ADDON_VERSION)
std::string training_python_dir();  // its python folder
std::string training_python();      // its python\python.exe
std::string training_ffmpeg_dir();  // its ffmpeg folder
// Where train.py and the other scripts are: <program>\training (installed), else the repo (a developer build).
std::string training_scripts_dir();
// Points the embeddable Python at its packages and at the scripts folder (its python313._pth), in python_dir.
bool write_python_pth(const std::string& python_dir, const std::string& scripts_dir);

int training_addon_selftest();           // part of --uitest; 0 on pass
