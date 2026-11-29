#pragma once
// Every folder the player uses, and the files in them it keeps for itself.
// The settings folder: $XDG_CONFIG_HOME/open-player, else %APPDATA%\open-player (Linux: ~/.config/open-player).
// The data folder: $XDG_DATA_HOME/Open Player, else %LOCALAPPDATA%\Open Player (Linux: ~/.local/share/open-player).
// Both variables are honoured on Windows too: the selftests point them at a temp folder.
#include <filesystem>
#include <string>

std::string config_dir();
std::string recent_file();     // recent.txt
std::string settings_file();   // settings.txt
std::string positions_file();  // positions.txt
std::string training_file();   // training.json, written by train.py (train.py finds this folder the same way)
std::string stop_file();       // training.stop beside it, which tells train.py to stop
std::string log_file();        // open-player.log

std::string user_data_dir();       // the user's model (vsr.onnx) and the add-ons
std::string addon_dir();           // tensorrt: the TensorRT add-on
std::string rtx_addon_dir();       // tensorrt-rtx: the TensorRT for RTX add-on
std::string training_addon_dir();  // training: the Training add-on (Python, PyTorch, FFmpeg)
std::string training_work_dir();   // training-work: the player's own training run

std::string exe_path();     // this program's own file
std::string program_dir();  // the folder it is in
bool installed_copy();      // installed by the installer (installed.txt beside the program)
std::string assets_dir();   // assets_dir_from(program_dir())
// assets\ beside dir (installed), or one or two levels up (a build folder in the repo)
std::string assets_dir_from(const std::filesystem::path& dir);
int paths_selftest();  // part of --uitest; 0 on pass
