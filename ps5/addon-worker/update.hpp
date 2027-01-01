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
// The same with the index of a release (protocol.h) and only the parts of its ZIP
// that differ, one after the other. `fetch` returns a file with these bytes of
// the ZIP, which is closed here, or -errno; `before` and `all` are how much was
// asked for already and in the end. -E2BIG: so much differs that the whole ZIP
// is the better way.
using FetchPart = std::function<int(std::uint64_t offset, std::uint64_t size, const Digest &digest,
                                    std::uint64_t before, std::uint64_t all)>;
int update_stage_parts(const std::string &app, int index, std::uint64_t size, const Digest &digest,
                       const FetchPart &fetch, const std::function<bool(std::uint64_t, std::uint64_t)> &progress,
                       std::string &error);
int update_apply(const std::string &app, std::string &error);
// The folder that `link` names, if a file made there shows up in `mounted`,
// where the running launcher sees it. Empty when it does not.
std::string update_find_app(const std::string &link, const std::string &mounted, std::string &error);
}
