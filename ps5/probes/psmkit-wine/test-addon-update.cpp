// The launcher replacing its own files (ps5/addon-worker/update.cpp), also when
// the power goes out before any one of its changes to the disk.
#include <cassert>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <filesystem>
#include <fcntl.h>
#include <fstream>
#include <map>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <unistd.h>

static int changes_left = -1; // then the process ends, as with the power
static int fail_change = -1;  // or this change fails, for want of space
static bool change()
{
    if (changes_left >= 0 && !changes_left--) _exit(9);
    if (fail_change >= 0 && !fail_change--)
    {
        errno = ENOSPC;
        return false;
    }
    return true;
}
static int test_renameat(int a, const char *b, int c, const char *d) { return change() ? renameat(a, b, c, d) : -1; }
static int test_unlinkat(int a, const char *b, int c) { return change() ? unlinkat(a, b, c) : -1; }
static int test_mkdirat(int a, const char *b, mode_t c) { return change() ? mkdirat(a, b, c) : -1; }
static int test_fsync(int a) { return change() ? fsync(a) : -1; }
static ssize_t test_write(int a, const void *b, size_t c) { return change() ? write(a, b, c) : -1; }
#define renameat test_renameat
#define unlinkat test_unlinkat
#define mkdirat test_mkdirat
#define fsync test_fsync
#define write test_write
#include "../../addon-worker/update.cpp"
#undef renameat
#undef unlinkat
#undef mkdirat
#undef fsync
#undef write

using namespace forever::addon_worker;
using Tree = std::map<std::string, std::string>;
static std::string root, app;

static void put(const std::string &path, const std::string &text)
{
    for (auto slash = path.find('/', 1); slash != path.npos; slash = path.find('/', slash + 1))
        mkdir(path.substr(0, slash).c_str(), 0755);
    std::ofstream(path, std::ios::binary) << text;
}

static void read_tree(const std::string &folder, const std::string &prefix, Tree &tree)
{
    DIR *directory = opendir(folder.c_str());
    assert(directory);
    while (const auto *entry = readdir(directory))
    {
        const std::string name = entry->d_name, path = folder + "/" + name;
        struct stat info{};
        if (name == "." || name == "..") continue;
        assert(!lstat(path.c_str(), &info));
        if (S_ISDIR(info.st_mode)) read_tree(path, prefix + name + "/", tree);
        else
        {
            std::ifstream file(path, std::ios::binary);
            tree[prefix + name] = std::string(std::istreambuf_iterator<char>(file), {});
        }
    }
    closedir(directory);
}

static Tree tree_of(const std::string &folder)
{
    Tree tree;
    read_tree(folder, "", tree);
    return tree;
}

static void empty_app(const Tree &tree)
{
    assert(!system(("rm -rf '" + app + "'").c_str()));
    for (const auto &[path, text] : tree) put(app + "/" + path, text);
}

static std::string archive(const Tree &tree, const std::string &top = "PPSA99030/")
{
    const auto path = root + "/archive.zip";
    mz_zip_archive zip{};
    unlink(path.c_str());
    assert(mz_zip_writer_init_file(&zip, path.c_str(), 0));
    for (const auto &[name, text] : tree)
        assert(mz_zip_writer_add_mem(&zip, (top + name).c_str(), text.data(), text.size(), 6));
    assert(mz_zip_writer_finalize_archive(&zip) && mz_zip_writer_end(&zip));
    return path;
}

static Digest hash_of(const std::string &bytes)
{
    sha256_context hash;
    Digest digest;
    sha256_init(&hash);
    sha256_update(&hash, reinterpret_cast<const unsigned char *>(bytes.data()), bytes.size());
    sha256_final(&hash, digest.data());
    return digest;
}

static std::string text_of(const std::string &path)
{
    std::ifstream file(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(file), {});
}

/* As release/package.py makes it. */
static std::string index_of(const std::string &zip_path)
{
    const auto zip = text_of(zip_path);
    const auto number = [&](std::size_t at, int bytes)
    {
        std::uint64_t value = 0;
        for (int i = 0; i < bytes; i++) value |= static_cast<std::uint64_t>(static_cast<unsigned char>(zip[at + i])) << (i * 8);
        return value;
    };
    const auto append = [](std::string &text, std::uint64_t value)
    { for (int i = 0; i < 8; i++) text += static_cast<char>(value >> (i * 8)); };
    const auto last = zip.rfind("PK\5\6");
    const auto files = number(last + 10, 2), directory = number(last + 16, 4);
    std::string index = AW_INDEX_MAGIC;
    append(index, files);
    append(index, directory);
    const auto whole = hash_of(zip);
    index.append(reinterpret_cast<const char *>(whole.data()), whole.size());
    std::vector<std::uint64_t> starts;
    for (std::size_t at = directory; starts.size() < files;
         at += 46 + number(at + 28, 2) + number(at + 30, 2) + number(at + 32, 2)) starts.push_back(number(at + 42, 4));
    starts.push_back(directory);
    for (std::size_t i = 0; i < files; i++)
    {
        const auto digest = hash_of(zip.substr(starts[i], starts[i + 1] - starts[i]));
        index.append(reinterpret_cast<const char *>(digest.data()), digest.size());
    }
    return index + zip.substr(directory);
}

static bool by_parts;        // every test runs both ways
static int fetches, bad_part = -1; // that one arrives damaged
static std::uint64_t fetched;

static int stage_index(const std::string &zip_path, const std::string &index, std::string &error, int stop_at = -1,
                       bool wrong_digest = false)
{
    const auto zip = text_of(zip_path);
    auto digest = hash_of(index);
    if (wrong_digest) digest[0] ^= 1;
    { std::ofstream(root + "/index", std::ios::binary) << index; }
    const int descriptor = open((root + "/index").c_str(), O_RDONLY);
    error.clear();
    fetches = 0;
    fetched = 0;
    const int result = update_stage_parts(app, descriptor, index.size(), digest,
        [&](std::uint64_t offset, std::uint64_t size, const Digest &part, std::uint64_t before, std::uint64_t all)
        {
            auto bytes = zip.substr(offset, size);
            assert(bytes.size() == size && before == fetched && before + size <= all && hash_of(bytes) == part);
            fetched += size;
            if (fetches++ == bad_part) bytes[size / 2] ^= 1;
            { std::ofstream(root + "/part", std::ios::binary) << bytes; }
            return open((root + "/part").c_str(), O_RDONLY);
        },
        [&](std::uint64_t done, std::uint64_t total) { assert(done <= total); return stop_at < 0 || stop_at--; }, error);
    close(descriptor);
    assert(!result == error.empty());
    return result;
}

static int stage(const std::string &path, std::string &error, int stop_at = -1, bool wrong_digest = false)
{
    if (by_parts) return stage_index(path, index_of(path), error, stop_at, wrong_digest);
    const auto bytes = text_of(path);
    auto digest = hash_of(bytes);
    if (wrong_digest) digest[0] ^= 1;
    const int descriptor = open(path.c_str(), O_RDONLY);
    error.clear();
    const int result = update_stage(app, descriptor, bytes.size(), digest,
        [&](std::uint64_t done, std::uint64_t total) { assert(done <= total); return stop_at < 0 || stop_at--; }, error);
    close(descriptor);
    assert(!result == error.empty());
    return result;
}

static int apply(std::string &error)
{
    error.clear();
    const int result = update_apply(app, error);
    assert(!result == error.empty());
    return result;
}

static const std::string big(3u << 20, 'n');
/* The rest of the launcher, which stays: a real directory is never a small one. */
static Tree with_the_rest(Tree tree)
{
    for (int i = 0; i < 40; i++)
        tree["wine-title/lib/wine/x86_64-windows/one-of-the-many-that-stay-" + std::to_string(i)] = std::string(200, 'r');
    /* It does not get smaller, so that the parts are less than half of it. */
    std::string noise;
    for (unsigned i = 0, value = 1; i < 20000; i++) noise += static_cast<char>((value = value * 1103515245 + 12345) >> 16);
    tree["wine-title/noise"] = noise;
    return tree;
}
static Tree before()
{
    return with_the_rest({{"eboot.bin", "old eboot"}, {"game.bin", "old game"}, {"sce_sys/param.json", "{\"titleId\": \"PPSA99030\"}"},
            {"sce_module/libc.prx", "libc"}, {"wine-title/a.dll", "same"}, {"wine-title/b.dll", "old b"},
            {"wine-title/gone.dll", "not in the new one"}, {"wine-title/z.dll", "same, and last"},
            {"wine/direct-game", "the user's"}});
}
static Tree release()
{
    return with_the_rest({{"eboot.bin", "new eboot"}, {"game.bin", big}, {"sce_sys/param.json", "{\"titleId\": \"PPSA99030\", \"v\": 2}"},
            {"sce_module/libc.prx", "libc"}, {"wine-title/a.dll", "same"}, {"wine-title/b.dll", "new b"},
            {"wine-title/deep/er/c.dll", "added"}, {"wine-title/empty", ""}, {"wine-title/z.dll", "same, and last"}});
}
static Tree after()
{
    auto tree = release();
    tree["wine-title/gone.dll"] = "not in the new one"; // what is not in the release stays
    tree["wine/direct-game"] = "the user's";
    return tree;
}

static bool begun() { return !access((app + "/.forever-update/applying").c_str(), F_OK) &&
                             !access((app + "/.forever-update/plan").c_str(), F_OK); }

static Tree without_staging()
{
    auto tree = tree_of(app);
    std::erase_if(tree, [](const auto &file) { return file.first.starts_with(".forever-update"); });
    return tree;
}

static void test_update()
{
    std::string error;
    const auto zip = archive(release());
    empty_app(before());
    assert(!apply(error)); // nothing to do
    assert(!stage(zip, error));
    assert(without_staging() == before()); // still the old one
    assert(!stage(zip, error)); // again, instead of the first
    assert(!apply(error));
    assert(tree_of(app) == after());
    assert(!apply(error) && tree_of(app) == after());
    assert(stage(zip, error) == -EALREADY && tree_of(app) == after());
}

static void test_refused()
{
    std::string error;
    auto tree = release();
    const auto refused = [&](const std::string &zip, int expected, bool wrong = false)
    {
        empty_app(before());
        const int result = stage(zip, error, -1, wrong);
        if (result != expected) std::fprintf(stderr, "%d %s\n", result, error.c_str());
        assert(result == expected && tree_of(app) == before());
    };
    refused(archive(tree), -EBADMSG, true);
    refused(archive(tree, "OTHER/"), -EBADMSG);
    tree["sce_module/libc.prx"] = "another";
    refused(archive(tree), -EXDEV);
    for (const char *name : {"../x", "a/../x", "/x", "a//x", "a b", "a\\b", ".forever-update/plan"})
    {
        tree = release();
        tree[name] = "x";
        /* The writer itself refuses some of them. */
        mz_zip_archive zip{};
        const auto path = root + "/bad.zip";
        unlink(path.c_str());
        assert(mz_zip_writer_init_file(&zip, path.c_str(), 0));
        bool made = true;
        for (const auto &[file, text] : tree)
            made = mz_zip_writer_add_mem(&zip, ("PPSA99030/" + file).c_str(), text.data(), text.size(), 6) && made;
        assert(mz_zip_writer_finalize_archive(&zip) && mz_zip_writer_end(&zip));
        if (made) refused(path, -EBADMSG);
    }
    tree = release();
    tree.erase("eboot.bin");
    refused(archive(tree), -EBADMSG);
    put(root + "/text.zip", "not a ZIP file");
    if (!by_parts) refused(root + "/text.zip", -EBADMSG);
    /* Stopped at every step that reports. */
    const auto zip = archive(release());
    for (int step = 0;; step++)
    {
        empty_app(before());
        const int result = stage(zip, error, step);
        if (!result) { assert(step > 10); break; }
        assert(result == -ECANCELED && tree_of(app) == before());
    }
    /* Another program's folder. */
    auto other = before();
    other["sce_sys/param.json"] = "{\"titleId\": \"PPSA00001\"}";
    empty_app(other);
    assert(stage(zip, error) == -ENOTDIR && apply(error) == -ENOTDIR && tree_of(app) == other);
    /* What a file cannot replace is found before anything is: a folder, a file
     * where a folder has to be, a pipe, which must not be waited for either. */
    for (const char *in_the_way : {"mkdir wine-title/b.dll.x; rm wine-title/b.dll; mv wine-title/b.dll.x wine-title/b.dll",
                                   "echo x > wine-title/deep", "mkdir -p wine-title/deep; echo x > wine-title/deep/er",
                                   "rm wine-title/b.dll; mkfifo wine-title/b.dll"})
    {
        empty_app(before());
        assert(!system(("cd '" + app + "'; " + in_the_way).c_str()));
        assert(stage(zip, error) < 0 && strstr(error.c_str(), "in the place of"));
        assert(access((app + "/.forever-update").c_str(), F_OK) && !apply(error));
        std::ifstream game(app + "/game.bin");
        assert(std::string(std::istreambuf_iterator<char>(game), {}) == "old game");
    }
    /* A link to somewhere else is replaced itself, but never followed. */
    empty_app(before());
    assert(!unlink((app + "/wine-title/b.dll").c_str()));
    put(root + "/outside", "outside");
    assert(!symlink((root + "/outside").c_str(), (app + "/wine-title/b.dll").c_str()));
    assert(!stage(zip, error) && !apply(error) && tree_of(app) == after());
    assert(tree_of(root).at("outside") == "outside");
    empty_app(before());
    assert(!system(("mv '" + app + "/wine-title' '" + root + "/elsewhere'; ln -s ../elsewhere '" + app + "/wine-title'").c_str()));
    assert(stage(zip, error) < 0 && !apply(error));
    assert(tree_of(root + "/elsewhere").at("b.dll") == "old b");
    unlink((app + "/wine-title").c_str());
    assert(!system(("rm -rf '" + root + "/elsewhere'").c_str()));
}

/* Whatever is interrupted: old or, once begun, new after the next start. */
static void test_power_loss()
{
    const auto zip = archive(release());
    std::string error;
    int steps = 0, finished = 0, untouched = 0;
    for (bool ended = false; !ended; steps++)
    {
        empty_app(before());
        const pid_t child = fork();
        if (!child)
        {
            changes_left = steps;
            const bool ok = !stage(zip, error) && !apply(error);
            _exit(ok ? 0 : 1);
        }
        int status;
        assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) != 1);
        ended = !WEXITSTATUS(status);
        const auto now = without_staging();
        const bool planned = !access((app + "/.forever-update/plan").c_str(), F_OK);
        if (!begun() && !ended) assert(now == before() || now == after());
        /* The recovery is interrupted too, at every one of its steps. */
        if (begun())
            for (int again = 0; again < 4 && begun(); again++)
            {
                const pid_t second = fork();
                if (!second)
                {
                    changes_left = again;
                    _exit(apply(error) ? 1 : 0);
                }
                assert(waitpid(second, &status, 0) == second && WIFEXITED(status) && WEXITSTATUS(status) != 1);
            }
        assert(!apply(error));
        const auto result = tree_of(app);
        assert(result == after() || (result == before() && !planned));
        (result == after() ? finished : untouched)++;
        assert(!apply(error) && tree_of(app) == result);
    }
    std::printf("power loss: %d places, %d finished, %d untouched\n", steps, finished, untouched);
    assert(finished > 20 && untouched > 10);
}

static void test_write_errors()
{
    const auto zip = archive(release());
    std::string error;
    for (int step = 0;; step++)
    {
        empty_app(before());
        fail_change = step;
        const int staged = stage(zip, error);
        const int applied = staged ? staged : apply(error);
        const bool all = fail_change >= 0;
        fail_change = -1;
        if (staged) assert(without_staging() == before());
        /* No failure in the middle is taken for the end. */
        if (applied && !begun()) assert(without_staging() == before() || without_staging() == after());
        if (!applied) assert(without_staging() == after());
        assert(!apply(error));
        const auto now = tree_of(app);
        assert(now == before() || now == after());
        if (all) break;
    }
}

static void test_damaged()
{
    const auto zip = archive(release());
    std::string error;
    /* An earlier plan does not outlive an update that fails. */
    empty_app(before());
    assert(!stage(zip, error) && !access((app + "/.forever-update/plan").c_str(), F_OK));
    assert(stage(zip, error, -1, true) == -EBADMSG && tree_of(app) == before());
    empty_app(before());
    assert(!stage(zip, error));
    put(app + "/.forever-update/1", "damaged");
    assert(apply(error) == -EBADMSG && tree_of(app) == before()); // forgotten
    assert(!stage(zip, error));
    /* One wrong character anywhere, also one that still reads as a plan. */
    {
        std::ifstream file(app + "/.forever-update/plan", std::ios::binary);
        const std::string plan(std::istreambuf_iterator<char>(file), {});
        for (std::size_t i = 0; i < plan.size(); i++)
            for (const char wrong : {'0', '1', ' ', 'a'})
            {
                if (plan[i] == wrong) continue;
                auto damaged = plan;
                damaged[i] = wrong;
                put(app + "/.forever-update/plan", damaged);
                put(app + "/.forever-update/applying", "");
                assert(apply(error) == -EBADMSG && begun() && without_staging() == before());
            }
        assert(!unlink((app + "/.forever-update/applying").c_str()));
    }
    for (const char *plan : {"", "end 0\n", "end 1\n", "00000000 1 a\n", "00000000 1 ../a\nend 1\n", "00000000 1 a\nend 1\nx", "x",
                             "from 00000000 1\n", "from 00000000 1\nend 0\n", "from 00000000 1 a\n00000000 1 a\nend 1\n"})
    {
        put(app + "/.forever-update/plan", plan);
        assert(apply(error) == -EBADMSG && tree_of(app) == before());
        assert(!stage(zip, error));
    }
    /* Begun, and then a file is lost: said, and tried again at the next start. */
    put(app + "/.forever-update/applying", "");
    assert(!unlink((app + "/.forever-update/1").c_str()));
    assert(apply(error) == -EBADMSG && begun() && stage(zip, error) == -EBUSY && begun());
}

/* A copy by hand over what was prepared, before or after it was begun. */
static void test_other_version()
{
    const auto zip = archive(release());
    std::string error;
    for (const bool applying : {false, true})
    {
        empty_app(before());
        assert(!stage(zip, error));
        if (applying)
        {
            put(app + "/.forever-update/applying", "");
            assert(!rename((app + "/.forever-update/0").c_str(), (app + "/game.bin").c_str()));
        }
        Tree third = before();
        third["eboot.bin"] = "third eboot";
        third["game.bin"] = "third game";
        for (const auto &[path, text] : third) put(app + "/" + path, text);
        assert(apply(error) == -ESTALE && tree_of(app) == third && !apply(error));
        /* The same version by hand is no other one. */
        empty_app(before());
        assert(!stage(zip, error));
        if (applying) put(app + "/.forever-update/applying", "");
        for (const auto &[path, text] : release()) put(app + "/" + path, text);
        /* What was prepared got damaged: it must not replace what is right. */
        if (applying)
            for (int i = 0; i < 6; i += 2) put(app + "/.forever-update/" + std::to_string(i), "damaged");
        assert(!apply(error) && tree_of(app) == after());
    }
}

/* Only of what differs, and never anything but what the release has. */
static void test_parts()
{
    const auto zip = archive(release());
    const auto index = index_of(zip);
    std::string error;
    by_parts = false;
    empty_app(before());
    assert(!stage(zip, error));
    const auto whole = tree_of(app);
    by_parts = true;
    empty_app(before());
    assert(!stage(zip, error) && tree_of(app) == whole && fetches == 6);
    assert(fetched < std::filesystem::file_size(zip) / 2);
    /* A part that arrives damaged. */
    for (bad_part = 0; bad_part < 6; bad_part++)
    {
        empty_app(before());
        assert(stage(zip, error) == -EBADMSG && fetches == bad_part + 1 && tree_of(app) == before());
    }
    bad_part = -1;
    /* A list that is right in itself, but not for a ZIP like ours. */
    const auto refused = [&](std::string wrong)
    {
        empty_app(before());
        const int result = stage_index(zip, wrong, error);
        assert(result == -EBADMSG && !fetches && tree_of(app) == before());
    };
    refused("");
    refused(index.substr(0, AW_INDEX_HEADER_BYTES - 1));
    refused(index.substr(0, AW_INDEX_HEADER_BYTES + 40));
    refused(index.substr(0, index.size() - 1));
    refused("X" + index.substr(1));
    for (const std::size_t at : {8, 9, 15, 16, 17, 23})
    {
        auto wrong = index;
        wrong[at] ^= 1;
        refused(wrong);
    }
    auto second = index; // where the second file begins, in the directory
    const auto files = static_cast<unsigned char>(index[8]);
    const auto directory = AW_INDEX_HEADER_BYTES + files * sizeof(Digest);
    second[index.find("PK\1\2", directory + 4) + 42] = 0;
    second[index.find("PK\1\2", directory + 4) + 43] = 0;
    refused(second);
    /* Too much of it, then the whole ZIP is better. */
    auto old = before();
    old["wine-title/noise"] = "other";
    empty_app(old);
    assert(stage(zip, error) == -E2BIG && !fetches && tree_of(app) == old);
    /* A folder of another program, an unfinished update: as for the ZIP. */
    empty_app(before());
    assert(!stage(zip, error));
    put(app + "/.forever-update/applying", "");
    assert(stage(zip, error) == -EBUSY && begun());
}

static void test_find_app()
{
    std::string error;
    empty_app(before());
    assert(!symlink(app.c_str(), (root + "/mounted").c_str()) && !mkdir((root + "/other").c_str(), 0755));
    put(root + "/mount.lnk", app + "\n");
    assert(update_find_app(root + "/mount.lnk", root + "/mounted", error) == app && tree_of(app) == before());
    assert(update_find_app(root + "/mount.lnk", root + "/other", error).empty() && tree_of(app) == before());
    for (const std::string &link : {std::string(), std::string("relative"), app + "/../app", root + "/none"})
    {
        put(root + "/mount.lnk", link);
        assert(update_find_app(root + "/mount.lnk", root + "/mounted", error).empty() && !error.empty());
    }
    assert(update_find_app(root + "/no.lnk", root + "/mounted", error).empty());
}

int main()
{
    char folder[] = "/tmp/forever-addon-update-XXXXXX";
    assert(mkdtemp(folder));
    root = folder;
    app = root + "/app";
    for (const bool parts : {false, true})
    {
        by_parts = parts;
        test_update();
        test_refused();
        test_power_loss();
        test_write_errors();
        test_damaged();
        test_other_version();
    }
    test_parts();
    test_find_app();
    assert(!system(("rm -rf '" + root + "'").c_str()));
    std::puts("addon-update: all tests passed");
    return 0;
}
