/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "GtaxlHealth.h"

#include <android-base/file.h>
#include <android-base/logging.h>
#include <android-base/parseint.h>
#include <android-base/strings.h>

namespace aidl::android::hardware::health {

namespace {

constexpr const char* kChargerInputCurrentLimit =
        "/sys/class/power_supply/sm5703-charger/input_current_limit";
constexpr const char* kChargerUsbType = "/sys/class/power_supply/sm5703-charger/usb_type";

constexpr const char* kWakeLock = "/sys/power/wake_lock";
constexpr const char* kWakeUnlock = "/sys/power/wake_unlock";
constexpr const char* kUsbWakeLockName = "gtaxl_usb";

// Longest spurious unplug seen is ~2.4 s
constexpr std::chrono::milliseconds kUnpluggedDebounce{5000};

template <typename D>
long long Ms(D d) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(d).count();
}

}  // namespace

bool GtaxlHealth::DebouncedChargerOnline(bool online) {
    const auto now = Clock::now();
    if (online) {
        if (unplugged_since_) {
            LOG(WARNING) << "power back after " << Ms(now - *unplugged_since_)
                         << " ms: spurious unplug ignored";
            unplugged_since_.reset();
        }
        seen_online_ = true;
        return true;
    }

    if (!seen_online_) return false;
    if (!unplugged_since_) {
        unplugged_since_ = now;
        LOG(WARNING) << "power absent: confirming in " << kUnpluggedDebounce.count()
                     << " ms";
    }
    if (now - *unplugged_since_ < kUnpluggedDebounce) return true;

    LOG(WARNING) << "unplug confirmed after " << Ms(now - *unplugged_since_) << " ms";
    unplugged_since_.reset();
    seen_online_ = false;
    return false;
}

int GtaxlHealth::OnPrepareToWait() {
    int timeout = Health::OnPrepareToWait();
    if (!unplugged_since_) return timeout;

    auto left = Ms(*unplugged_since_ + kUnpluggedDebounce - Clock::now());
    int wait = left > 0 ? static_cast<int>(left) : 0;
    return timeout < 0 ? wait : std::min(timeout, wait);
}

void GtaxlHealth::UpdateHealthInfo(HealthInfo* health_info) {
    const bool online = health_info->chargerAcOnline || health_info->chargerUsbOnline;
    if (stay_awake_for_usb_) UpdateUsbWakeLock(online);
    if (!online || health_info->maxChargingCurrentMicroamps > 0) return;

    std::string limit;
    int microamps;
    if (::android::base::ReadFileToString(kChargerInputCurrentLimit, &limit) &&
        ::android::base::ParseInt(::android::base::Trim(limit), &microamps, 1)) {
        health_info->maxChargingCurrentMicroamps = microamps;
    }
}

void GtaxlHealth::UpdateUsbWakeLock(bool online) {
    // The type in use is in brackets. SDP and CDP are ports of a computer or
    // hub, DCP is a wall charger.
    std::string type;
    const bool computer = online && ::android::base::ReadFileToString(kChargerUsbType, &type) &&
                          (type.find("[SDP]") != std::string::npos ||
                           type.find("[CDP]") != std::string::npos);
    // The kernel keeps the lock when this service dies: the first call always
    // writes, so that a restart cannot leave it behind.
    if (usb_wake_lock_ == computer) return;

    if (!::android::base::WriteStringToFile(kUsbWakeLockName, computer ? kWakeLock : kWakeUnlock)) {
        // Unlocking fails with EINVAL if there is no such lock yet
        if (computer || errno != EINVAL) {
            PLOG(ERROR) << "cannot " << (computer ? "take" : "release") << " the USB wake lock";
            return;
        }
    }
    usb_wake_lock_ = computer;
}

bool GtaxlChargerCallback::ChargerIsOnline() {
    return service_->DebouncedChargerOnline(ChargerCallback::ChargerIsOnline());
}

}  // namespace aidl::android::hardware::health
