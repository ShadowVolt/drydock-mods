// SPDX-License-Identifier: MIT
// Every text token and log message of the part-fx mod. Plain American English, short.
#pragma once

namespace words {

constexpr const char* kStarted = "part-fx started";
constexpr const char* kStopped = "part-fx stopped";
constexpr const char* kTagPrefix = "#osm1-";
constexpr const char* kAnimPrefix = "#osm1-anim-";
constexpr const char* kLightPrefix = "#osm1-light-";
constexpr const char* kModelPrefix = "#osm1-model-";
constexpr const char* kModelsFile = "models.json";
constexpr const char* kClipExt = ".osma";

// In the log behind "<pack>: <file> ".
constexpr const char* kMissing = "is missing or larger than 4 MB";
constexpr const char* kDamaged = "is damaged or not of this format";
constexpr const char* kTooManyTriangles = "has more than 50,000 triangles";
constexpr const char* kPackTooLarge = "is left out: the pack is over 200,000 triangles or 32 MB";
constexpr const char* kBadPicture = "is no .png of up to 2048 x 2048 pixels";
constexpr const char* kBodyClip = "is a clip for the standard body, not for a model of your own";
constexpr const char* kNothingToMove = "moves no bone of this rig";
constexpr const char* kNotInPack = "can't be read from models.json";
constexpr const char* kRefused = "can't be drawn";
constexpr const char* kTooManyModels = "is left out: 256 models are loaded";
constexpr const char* kTooManyClips = "is left out: 256 clips are loaded";

constexpr const char* kOptAnimations = "animations";
constexpr const char* kOptLights = "lights";
constexpr const char* kOptCustomModels = "custom-models";

} // namespace words
