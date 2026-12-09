/*
 * Copyright (C) 2024 Sky UK
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation;
 * version 2.1 of the License.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 */

#pragma once
#include <MediaCommon.h>

#include <cstdint>
#include <limits>

constexpr double kDefaultVolume{1.0};
constexpr uint32_t kDefaultVolumeDuration{0};
// Duration sent to the server for an audio-fade requested with 0 ms. setVolume() with duration 0 is an immediate
// stream volume change, so a zero-duration fade is signalled with this sentinel instead. Must match the server's
// kInstantAudioFadeDuration.
constexpr uint32_t kInstantAudioFadeDuration{std::numeric_limits<uint32_t>::max()};
constexpr firebolt::rialto::EaseType kDefaultEaseType{firebolt::rialto::EaseType::EASE_LINEAR};
constexpr bool kDefaultMute{false};
constexpr bool kDefaultLowLatency{false};
constexpr bool kDefaultSync{false};
constexpr bool kDefaultSyncOff{false};
constexpr int32_t kDefaultStreamSyncMode{0};
constexpr uint32_t kDefaultFadeVolume{0};
constexpr const char *kDefaultAudioFade = "100,0,L";
constexpr uint32_t kDefaultBufferingLimit{750};
constexpr bool kDefaultUseBuffering{false};
