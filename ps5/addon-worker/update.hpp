// Forever Launcher - replaces the launcher's own files with those of a release.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "addon-worker.hpp"

namespace forever::addon_worker
{
// Both return 0 or -errno, with the reason in `error`. Only one may run.
//
// update_stage changes nothing that is in use: it checks the whole archive
// against its size and SHA-256, puts the files that differ from the installed
// ones in <app>/AW_UPDATE_DIRECTORY and writes the plan last. `progress`
// returns false to stop.
//
// update_apply does what the plan says, or nothing without one. From the mark
// AW_UPDATE_APPLYING on it has to be finished; it can be repeated until it is.
int update_stage(const std::string &app, int archive, std::uint64_t size, const Digest &digest,
                 const std::function<bool(std::uint64_t, std::uint64_t)> &progress,
                 std::string &error);
int update_apply(const std::string &app, std::string &error);
// The folder that `link` names, if a file made there shows up in `mounted`,
// where the running launcher sees it. Empty when it does not.
std::string update_find_app(const std::string &link, const std::string &mounted, std::string &error);
}
