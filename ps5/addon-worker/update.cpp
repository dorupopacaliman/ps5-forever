// Forever Launcher - replaces the launcher's own files with those of a release.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "update.hpp"
#include "third_party/miniz/miniz.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <set>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

namespace forever::addon_worker
{
namespace
{
constexpr const char *kTop = AW_TITLE_ID "/";
constexpr const char *kLast = "eboot.bin"; // finishes an update that was interrupted
constexpr std::uint64_t kSpare = 64u << 20;
constexpr std::size_t kBuffer = 1u << 20;

struct File
{
    std::string path;
    std::uint64_t size = 0;
    std::uint32_t crc = 0;
    mz_uint index = 0; // in the archive
};

class Fd
{
  public:
    explicit Fd(int value = -1) : value_(value) {}
    Fd(const Fd &) = delete;
    Fd &operator=(const Fd &) = delete;
    ~Fd() { if (value_ >= 0) close(value_); }
    int get() const { return value_; }
    int close_now() { const int value = value_; value_ = -1; return close(value); }
  private:
    int value_;
};

int fail(std::string &error, const std::string &what, int code)
{
    error = what;
    return code > 0 ? -code : code ? code : -EIO;
}

int open_directory(int parent, const std::string &name)
{
    return openat(parent, name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
}

// Some file systems of external drives cannot sync a folder.
int sync_directory(int directory)
{
    return fsync(directory) && errno != EINVAL && errno != ENOTSUP && errno != EOPNOTSUPP ? -errno : 0;
}

bool safe_path(const std::string &path)
{
    if (path.empty() || path.size() > 512 || path.starts_with(AW_UPDATE_DIRECTORY)) return false;
    for (std::size_t start = 0;;)
    {
        const auto slash = path.find('/', start);
        const auto part = path.substr(start, slash - start);
        if (part.empty() || part == "." || part == "..") return false;
        for (const unsigned char c : part) if (c <= ' ' || c >= 127 || c == '\\') return false;
        if (slash == path.npos) return true;
        start = slash + 1;
    }
}

// The folder that holds `path`, never through a link, and the name in it.
int open_parent(int app, const std::string &path, bool create, std::string &name)
{
    int current = dup(app);
    std::size_t start = 0;
    for (auto slash = path.find('/'); current >= 0 && slash != path.npos;
         start = slash + 1, slash = path.find('/', start))
    {
        const auto part = path.substr(start, slash - start);
        int next = open_directory(current, part);
        if (next < 0 && errno == ENOENT && create)
        {
            if (mkdirat(current, part.c_str(), 0755) && errno != EEXIST) next = -1;
            else if (sync_directory(current)) next = -1;
            else next = open_directory(current, part);
        }
        const int saved = errno;
        close(current);
        errno = saved;
        current = next;
    }
    name = path.substr(start);
    return current;
}

// 1 when it is a file with this content, 0 when it is not, or -errno.
int same_file(int parent, const std::string &name, const File &expected, std::vector<char> &buffer)
{
    Fd file(openat(parent, name.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    struct stat info{};
    mz_ulong crc = MZ_CRC32_INIT;
    std::uint64_t done = 0;
    if (file.get() < 0) return errno == ENOENT || errno == ENOTDIR || errno == ELOOP || errno == EMLINK ? 0 : -errno;
    if (fstat(file.get(), &info)) return -errno;
    if (!S_ISREG(info.st_mode) || static_cast<std::uint64_t>(info.st_size) != expected.size) return 0;
    while (done < expected.size)
    {
        const auto count = read(file.get(), buffer.data(), buffer.size());
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) return -errno;
        if (!count) return 0;
        crc = mz_crc32(crc, reinterpret_cast<unsigned char *>(buffer.data()), static_cast<std::size_t>(count));
        done += static_cast<std::uint64_t>(count);
    }
    return done == expected.size && static_cast<std::uint32_t>(crc) == expected.crc;
}

int same_installed(int app, const File &file, std::vector<char> &buffer)
{
    std::string name;
    Fd parent(open_parent(app, file.path, false, name));
    if (parent.get() < 0) return errno == ENOENT || errno == ENOTDIR ? 0 : -errno;
    return same_file(parent.get(), name, file, buffer);
}

// Whether renaming a file to `path` will work: nothing there that is not a file
// (a link is replaced itself), and only real folders on the way.
int check_target(int app, const std::string &path)
{
    std::string name;
    struct stat info{};
    Fd parent(open_parent(app, path, false, name));
    if (parent.get() < 0) return errno == ENOENT ? 0 : -errno;
    if (fstatat(parent.get(), name.c_str(), &info, AT_SYMLINK_NOFOLLOW)) return errno == ENOENT ? 0 : -errno;
    return S_ISREG(info.st_mode) || S_ISLNK(info.st_mode) ? 0 : -EISDIR;
}

int remove_tree(int parent, const std::string &name, unsigned depth = 0)
{
    if (!unlinkat(parent, name.c_str(), 0) || errno == ENOENT) return 0;
    Fd directory(open_directory(parent, name));
    if (directory.get() < 0 || depth > 4) return -(errno ? errno : EIO);
    const int listed = dup(directory.get());
    DIR *entries = listed < 0 ? nullptr : fdopendir(listed);
    if (!entries)
    {
        const int saved = errno;
        if (listed >= 0) close(listed);
        return -saved;
    }
    std::vector<std::string> names;
    while (const auto *entry = readdir(entries))
        if (std::strcmp(entry->d_name, ".") && std::strcmp(entry->d_name, "..")) names.push_back(entry->d_name);
    closedir(entries);
    for (const auto &child : names)
        if (const int result = remove_tree(directory.get(), child, depth + 1)) return result;
    return unlinkat(parent, name.c_str(), AT_REMOVEDIR) ? -errno : 0;
}

int write_all(int file, const char *data, std::size_t size)
{
    while (size)
    {
        const auto count = write(file, data, size);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return count ? -errno : -EIO;
        data += count;
        size -= static_cast<std::size_t>(count);
    }
    return 0;
}

// Complete under its name, or not there.
int write_file(int directory, const char *name, const std::string &text)
{
    const std::string temporary = std::string(name) + ".new";
    Fd file(openat(directory, temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644));
    int result;
    if (file.get() < 0) return -errno;
    if ((result = write_all(file.get(), text.data(), text.size()))) return result;
    if (fsync(file.get()) || file.close_now() ||
        renameat(directory, temporary.c_str(), directory, name)) return -errno;
    return sync_directory(directory);
}

int exists(int directory, const char *name)
{
    struct stat info{};
    if (!fstatat(directory, name, &info, AT_SYMLINK_NOFOLLOW)) return 1;
    return errno == ENOENT ? 0 : -errno;
}

std::string last_line(std::size_t files, const std::string &lines)
{
    char text[64];
    std::snprintf(text, sizeof(text), "end %zu %08x\n", files, static_cast<unsigned>(
        mz_crc32(MZ_CRC32_INIT, reinterpret_cast<const unsigned char *>(lines.data()), lines.size())));
    return text;
}

// The eboot.bin that it is for, one line for each file, and last the number of
// them and the CRC of all lines before: never half a plan, nor a damaged one.
int read_plan(int directory, File &from, std::vector<File> &files)
{
    Fd file(openat(directory, AW_UPDATE_PLAN, O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
    std::string text;
    char buffer[4096];
    std::size_t at = 0;
    if (file.get() < 0) return -errno;
    for (;;)
    {
        const auto count = read(file.get(), buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) return -errno;
        if (!count) break;
        text.append(buffer, static_cast<std::size_t>(count));
        if (text.size() > 8u << 20) return -EBADMSG;
    }
    for (;;)
    {
        const auto end = text.find('\n', at);
        if (end == text.npos) return -EBADMSG;
        const std::string line = text.substr(at, end - at);
        unsigned long long size;
        unsigned crc;
        int used = 0;
        if (line.starts_with("end "))
            return end + 1 == text.size() && !files.empty() && line + "\n" == last_line(files.size(), text.substr(0, at)) ?
                       0 : -EBADMSG;
        at = end + 1;
        if (from.path.empty())
        {
            if (std::sscanf(line.c_str(), "from %8x %20llu%n", &crc, &size, &used) != 2 ||
                static_cast<std::size_t>(used) != line.size()) return -EBADMSG;
            from.path = kLast;
            from.size = size;
            from.crc = crc;
            continue;
        }
        if (std::sscanf(line.c_str(), "%8x %20llu %n", &crc, &size, &used) != 2 || !used) return -EBADMSG;
        File entry;
        entry.path = line.substr(static_cast<std::size_t>(used));
        entry.size = size;
        entry.crc = crc;
        if (!safe_path(entry.path) || files.size() >= kMaxArchiveEntries) return -EBADMSG;
        files.push_back(entry);
    }
}

std::size_t read_archive(void *opaque, mz_uint64 offset, void *buffer, std::size_t count)
{
    std::size_t done = 0;
    while (done < count)
    {
        const auto got = pread(*static_cast<int *>(opaque), static_cast<char *>(buffer) + done, count - done,
                               static_cast<off_t>(offset + done));
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) break;
        done += static_cast<std::size_t>(got);
    }
    return done;
}

struct Zip
{
    mz_zip_archive archive{};
    bool open = false;
    ~Zip() { if (open) mz_zip_reader_end(&archive); }
};

int list_files(mz_zip_archive *zip, std::vector<File> &files)
{
    const mz_uint count = mz_zip_reader_get_num_files(zip);
    std::set<std::string> seen;
    if (!count || count > kMaxArchiveEntries) return -EBADMSG;
    for (mz_uint index = 0; index < count; index++)
    {
        char name[MZ_ZIP_MAX_ARCHIVE_FILENAME_SIZE];
        mz_zip_archive_file_stat info{};
        File file;
        if (!mz_zip_reader_file_stat(zip, index, &info) || !info.m_is_supported || info.m_is_encrypted ||
            mz_zip_reader_get_filename(zip, index, nullptr, 0) > sizeof(name)) return -EBADMSG;
        mz_zip_reader_get_filename(zip, index, name, sizeof(name));
        const auto type = (info.m_external_attr >> 16) & 0170000u;
        file.path = name;
        if (!file.path.starts_with(kTop)) return -EBADMSG;
        file.path.erase(0, std::strlen(kTop));
        if (info.m_is_directory) continue; // made for the files in it
        if ((type && type != 0100000u) || !safe_path(file.path) || !seen.insert(file.path).second ||
            info.m_uncomp_size > kMaxArchiveBytes) return -EBADMSG;
        file.size = info.m_uncomp_size;
        file.crc = info.m_crc32;
        file.index = index;
        files.push_back(file);
    }
    /* Not another program's release, and not half of ours. */
    return seen.count(kLast) && seen.count("sce_sys/param.json") ? 0 : -EBADMSG;
}

int open_app(const std::string &app, std::string &error)
{
    std::string text(4096, 0);
    const int directory = open(app.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (directory < 0) return fail(error, "opening the launcher's folder", errno);
    Fd file(openat(directory, "sce_sys/param.json", O_RDONLY | O_CLOEXEC));
    const auto count = file.get() < 0 ? -1 : read(file.get(), text.data(), text.size());
    if (count <= 0 || text.find("\"" AW_TITLE_ID "\"") == text.npos)
    {
        close(directory);
        return fail(error, "this is not the launcher's folder", ENOTDIR);
    }
    return directory;
}

int check_archive(int archive, std::uint64_t size, const Digest &digest,
                  const std::function<bool(std::uint64_t)> &progress, std::vector<char> &buffer)
{
    struct stat info{};
    sha256_context hash;
    Digest actual;
    if (fstat(archive, &info)) return -errno;
    if (!S_ISREG(info.st_mode) || static_cast<std::uint64_t>(info.st_size) != size) return -EBADMSG;
    sha256_init(&hash);
    for (std::uint64_t done = 0; done < size;)
    {
        const auto count = read_archive(&archive, done, buffer.data(),
                                        std::min<std::uint64_t>(buffer.size(), size - done));
        if (!count) return -EIO;
        sha256_update(&hash, reinterpret_cast<unsigned char *>(buffer.data()), count);
        done += count;
        if (!progress(done)) return -ECANCELED;
    }
    sha256_final(&hash, actual.data());
    return actual == digest ? 0 : -EBADMSG;
}

int identify(int app, File &file, std::vector<char> &buffer)
{
    const Fd input(openat(app, file.path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    struct stat info{};
    mz_ulong crc = MZ_CRC32_INIT;
    if (input.get() < 0 || fstat(input.get(), &info)) return -errno;
    if (!S_ISREG(info.st_mode)) return -EISDIR;
    for (;;)
    {
        const auto count = read(input.get(), buffer.data(), buffer.size());
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) return -errno;
        if (!count) break;
        crc = mz_crc32(crc, reinterpret_cast<unsigned char *>(buffer.data()), static_cast<std::size_t>(count));
        file.size += static_cast<std::uint64_t>(count);
    }
    file.crc = static_cast<std::uint32_t>(crc);
    return 0;
}

std::string plan_line(const File &file)
{
    char line[64];
    std::snprintf(line, sizeof(line), "%08x %llu", static_cast<unsigned>(file.crc),
                  static_cast<unsigned long long>(file.size));
    return line;
}

struct Output
{
    int file;
    std::uint64_t written = 0;
    int error = 0;
    std::vector<char> held{}; // the unpacker hands over 32 KB at a time
    int flush()
    {
        const int result = write_all(file, held.data(), held.size());
        held.clear();
        return result;
    }
};

std::size_t write_output(void *opaque, mz_uint64 offset, const void *data, std::size_t count)
{
    auto &output = *static_cast<Output *>(opaque);
    const auto *bytes = static_cast<const char *>(data);
    if (offset != output.written) return 0;
    output.held.insert(output.held.end(), bytes, bytes + count);
    if (output.held.size() >= kBuffer && (output.error = output.flush())) return 0;
    output.written += count;
    return count;
}

int unpack(mz_zip_archive *zip, const File &file, int directory, const std::string &name)
{
    Fd target(openat(directory, name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0755));
    if (target.get() < 0) return -errno;
    Output output{target.get()};
    /* Also checks the CRC. */
    if (!mz_zip_reader_extract_to_callback(zip, file.index, write_output, &output, 0) ||
        output.written != file.size) return output.error ? output.error : -EBADMSG;
    if (const int result = output.flush()) return result;
    /* Not the archive's modes: a copy by FTP makes every file executable, which
     * is how the launcher is installed. An external drive has none. */
    fchmod(target.get(), 0755);
    return fsync(target.get()) || target.close_now() ? -errno : 0;
}
} // namespace

int update_stage(const std::string &app, int archive, std::uint64_t size, const Digest &digest,
                 const std::function<bool(std::uint64_t, std::uint64_t)> &progress, std::string &error)
{
    std::vector<char> buffer(kBuffer);
    std::vector<File> files, changed;
    std::uint64_t total = size, done = 0, needed = kSpare;
    struct statvfs space{};
    Zip zip;
    std::string plan;
    int result;
    const Fd folder(open_app(app, error));
    if (folder.get() < 0) return folder.get();
    {
        const Fd old(open_directory(folder.get(), AW_UPDATE_DIRECTORY));
        if (old.get() >= 0 && exists(old.get(), AW_UPDATE_PLAN) && exists(old.get(), AW_UPDATE_APPLYING))
            return fail(error, "an earlier update is not finished", EBUSY);
    }
    /* From here on a plan is that of this release. */
    if ((result = remove_tree(folder.get(), AW_UPDATE_DIRECTORY)) || (result = sync_directory(folder.get())))
        return fail(error, "removing an earlier update", result);
    if ((result = check_archive(archive, size, digest,
                                [&](std::uint64_t now) { return progress(now, total * 2); }, buffer)))
        return fail(error, result == -EBADMSG ? "the download is damaged" : "checking the download", result);
    zip.archive.m_pRead = read_archive;
    zip.archive.m_pIO_opaque = &archive;
    if (!(zip.open = mz_zip_reader_init(&zip.archive, size, 0)) || list_files(&zip.archive, files))
        return fail(error, "this is not a release of the launcher", EBADMSG);
    total = 0;
    for (const auto &file : files) total += file.size;
    /* The second half: every installed file is read once. */
    for (const auto &file : files)
    {
        if ((result = same_installed(folder.get(), file, buffer)) < 0)
            return fail(error, "reading " + file.path, result);
        const bool same = result;
        result = 0;
        done += file.size;
        if (!progress(total + done, total * 2)) return fail(error, "canceled", ECANCELED);
        if (same) continue;
        /* The system loads these before the launcher can finish an update. */
        if (file.path.starts_with("sce_module/"))
            return fail(error, "this version has to be installed by hand", EXDEV);
        if ((result = check_target(folder.get(), file.path)))
            return fail(error, "something else is in the place of " + file.path, result);
        changed.push_back(file);
        needed += file.size;
    }
    File from;
    from.path = kLast;
    if ((result = identify(folder.get(), from, buffer))) return fail(error, "reading " + from.path, result);
    plan = "from " + plan_line(from) + "\n";
    if (changed.empty()) return fail(error, "these files are already installed", EALREADY);
    std::stable_partition(changed.begin(), changed.end(), [](const File &file) { return file.path != kLast; });
    if (!fstatvfs(folder.get(), &space) &&
        static_cast<std::uint64_t>(space.f_bavail) * space.f_frsize < needed)
        return fail(error, "not enough free space", ENOSPC);
    if (mkdirat(folder.get(), AW_UPDATE_DIRECTORY, 0755))
        return fail(error, "writing to the launcher's folder", errno);
    {
        const Fd staging(open_directory(folder.get(), AW_UPDATE_DIRECTORY));
        if (staging.get() < 0) result = -errno;
        for (std::size_t i = 0; !result && i < changed.size(); i++)
        {
            const auto name = std::to_string(i);
            if (!progress(total * 2, total * 2)) result = -ECANCELED;
            else if (!(result = unpack(&zip.archive, changed[i], staging.get(), name)) &&
                     (result = same_file(staging.get(), name, changed[i], buffer)) >= 0)
                result = result ? 0 : -EIO;
            plan += plan_line(changed[i]) + " " + changed[i].path + "\n";
        }
        plan += last_line(changed.size(), plan);
        if (!result && !(result = sync_directory(staging.get())) && !(result = sync_directory(folder.get())) &&
            !(result = progress(total * 2, total * 2) ? 0 : -ECANCELED))
            result = write_file(staging.get(), AW_UPDATE_PLAN, plan);
    }
    if (!result) return 0;
    remove_tree(folder.get(), AW_UPDATE_DIRECTORY);
    return fail(error, result == -ENOSPC ? "not enough free space" :
                       result == -ECANCELED ? "canceled" : "preparing the new files", result);
}

int update_apply(const std::string &app, std::string &error)
{
    std::vector<char> buffer(kBuffer);
    std::vector<File> files;
    File from;
    int result, applying;
    const Fd folder(open_app(app, error));
    if (folder.get() < 0) return folder.get();
    const Fd staging(open_directory(folder.get(), AW_UPDATE_DIRECTORY));
    if (staging.get() < 0) return errno == ENOENT ? 0 : fail(error, "opening the prepared files", errno);
    if ((applying = exists(staging.get(), AW_UPDATE_APPLYING)) < 0)
        return fail(error, "reading the prepared files", applying);
    if ((result = read_plan(staging.get(), from, files)) && result != -ENOENT && applying)
        return fail(error, "reading the plan", result);
    if (!result && (result = same_installed(folder.get(), from, buffer)) >= 0)
    {
        for (const auto &file : files)
            if (!result && file.path == kLast) result = same_installed(folder.get(), file, buffer);
        if (!result)
        {
            /* Neither the version this is for nor the new one: another was
             * copied here by hand, over what was prepared. */
            result = remove_tree(folder.get(), AW_UPDATE_DIRECTORY);
            return fail(error, "another version was installed meanwhile", result ? result : ESTALE);
        }
        if (result > 0) result = 0;
    }
    if (result < 0 && result != -ENOENT && result != -EBADMSG) return fail(error, "reading eboot.bin", result);
    /* Each file is still to come, or already there. Only what is whole is moved. */
    std::vector<bool> whole(files.size());
    for (std::size_t i = 0; !result && i < files.size(); i++)
    {
        result = same_file(staging.get(), std::to_string(i), files[i], buffer);
        whole[i] = result > 0;
        if (result == 0 && applying)
            result = same_installed(folder.get(), files[i], buffer);
        if (result == 0) result = -EBADMSG;
        if (result < 0 && applying) return fail(error, "checking " + files[i].path, result);
        if (result > 0) result = 0;
    }
    if (result)
    {
        /* Not begun: the installed version is whole, so forget this one. No
         * plan is no update, or the clean-up of one that was finished. */
        const int removed = remove_tree(folder.get(), AW_UPDATE_DIRECTORY);
        if (removed) return fail(error, "removing the prepared files", removed);
        return result == -ENOENT ? 0 : fail(error, "the prepared files are damaged", result);
    }
    if (!applying && (result = write_file(staging.get(), AW_UPDATE_APPLYING, "")))
        return fail(error, "starting the update", result);
    for (std::size_t i = 0; i < files.size(); i++)
    {
        std::string name;
        const auto staged = std::to_string(i);
        if (!whole[i]) continue;
        const Fd parent(open_parent(folder.get(), files[i].path, true, name));
        if (parent.get() < 0 || renameat(staging.get(), staged.c_str(), parent.get(), name.c_str()))
            return fail(error, "replacing " + files[i].path, errno);
        if ((result = sync_directory(parent.get())) || (result = sync_directory(staging.get())))
            return fail(error, "saving " + files[i].path, result);
    }
    /* The plan goes first: without it nothing is left to do. */
    if (unlinkat(staging.get(), AW_UPDATE_PLAN, 0) || sync_directory(staging.get()))
        return fail(error, "finishing the update", errno);
    remove_tree(folder.get(), AW_UPDATE_DIRECTORY);
    return 0;
}

std::string update_find_app(const std::string &link, const std::string &mounted, std::string &error)
{
    char text[1024];
    struct stat info{};
    const std::string name = "/.forever-update-" + std::to_string(getpid());
    Fd file(open(link.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
    const auto count = file.get() < 0 ? -1 : read(file.get(), text, sizeof(text));
    if (count <= 0 || static_cast<std::size_t>(count) == sizeof(text))
    {
        error = "the launcher's folder is unknown";
        return {};
    }
    std::string app(text, static_cast<std::size_t>(count));
    while (!app.empty() && (app.back() == '\n' || app.back() == '\r' || app.back() == '/' || !app.back())) app.pop_back();
    if (app.empty() || app.front() != '/' || app.find("/../") != app.npos || app.find('\0') != app.npos)
    {
        error = "the launcher's folder is unknown";
        return {};
    }
    const Fd probe(open((app + name).c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644));
    if (probe.get() < 0)
    {
        error = "the launcher's folder cannot be written";
        return {};
    }
    const bool shown = !stat((mounted + name).c_str(), &info);
    unlink((app + name).c_str());
    if (shown) return app;
    error = "the running launcher is in another folder";
    return {};
}
}
