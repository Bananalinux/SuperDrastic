// The savestates' writer (filewriter.h).
#include "filewriter.h"
#include <unistd.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>

namespace bananads {

bool write_file_atomic(const std::string& path, const void* data, size_t n, int* err) {
    int e = 0;  // the first failing step's errno, taken at once (fclose would overwrite it)
    const auto fail = [&] {
        if (!e) e = errno ? errno : EIO;
    };
    errno = 0;  // (an fwrite that writes short may not set it: EIO then, not an old errno)
    std::string tmp = path + ".tmp";
    FILE* f = fopen(tmp.c_str(), "wb");
    if (!f) fail();
    else {
        if (!(fwrite(data, 1, n, f) == n && fflush(f) == 0 && fsync(fileno(f)) == 0)) fail();
        if (fclose(f) != 0) fail();
        if (!e && rename(tmp.c_str(), path.c_str()) != 0) fail();
    }
    if (err) *err = e;
    if (e) errno = e;
    return !e;
}

// strerror_r is the GNU one (returns the text, maybe not in buf) or the XSI one (returns 0 and fills buf): the
// overload picks whichever this libc has
static const char* strerror_r_text(const char* r, const char*) { return r; }
static const char* strerror_r_text(int r, const char* buf) { return r == 0 ? buf : nullptr; }

std::string error_text(int err) {
    char buf[128] = "";
    const char* t = strerror_r_text(strerror_r(err, buf, sizeof buf), buf);
    return t && *t ? t : "error " + std::to_string(err);
}

static double now_ms() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

FileWriter::FileWriter(std::function<void()> on_start) : on_start_(std::move(on_start)) {}

FileWriter::~FileWriter() {
    {
        std::lock_guard<std::mutex> l(mu_);
        stop_ = true;
    }
    work_cv_.notify_one();
    if (thr_.joinable()) thr_.join();  // (the thread empties the queue before it looks at stop_)
}

void FileWriter::write(const std::string& path, const void* data, size_t n, std::shared_ptr<const void> keep,
                       Done done) {
    std::shared_ptr<const void> old;  // (a replaced write's bytes and done, let go outside the lock)
    Done old_done;
    {
        std::lock_guard<std::mutex> l(mu_);
        Job* same = nullptr;
        for (Job& j : q_)
            if (j.path == path) same = &j;
        if (same) {
            old = std::move(same->keep);
            same->data = data;
            same->n = n;
            same->keep = std::move(keep);
            old_done = std::move(same->done);
            same->done = std::move(done);
        } else
            q_.push_back(Job{path, data, n, std::move(keep), std::move(done)});
        if (!thr_.joinable()) thr_ = std::thread([this] { run(); });
    }
    work_cv_.notify_one();
}

void FileWriter::write(const std::string& path, std::vector<uint8_t> bytes, Done done) {
    auto v = std::make_shared<std::vector<uint8_t>>(std::move(bytes));
    const void* data = v->data();
    const size_t n = v->size();
    write(path, data, n, std::move(v), std::move(done));
}

void FileWriter::write_pair(const std::string& path, const void* data, size_t n, std::shared_ptr<const void> keep,
                            const std::string& path2, const void* data2, size_t n2, std::shared_ptr<const void> keep2,
                            Done done, Done done2) {
    // path2 handed over from path's done, on the writer's thread: done runs before path's write counts as finished
    // (run() clears busy_on_ after it), so wait(path) can't return before path2 is queued, and flush() can't either
    write(path, data, n, std::move(keep),
          [this, path2, data2, n2, keep2 = std::move(keep2), done = std::move(done), done2 = std::move(done2)](
              bool ok, double ms, int err) {
              if (done) done(ok, ms, err);
              if (ok) write(path2, data2, n2, keep2, done2);
          });
}

void FileWriter::wait(const std::string& path) {
    std::unique_lock<std::mutex> l(mu_);
    idle_cv_.wait(l, [&] {
        if (busy_on_ && busy_ == path) return false;
        for (const Job& j : q_)
            if (j.path == path) return false;
        return true;
    });
}

void FileWriter::flush() {
    std::unique_lock<std::mutex> l(mu_);
    idle_cv_.wait(l, [&] { return q_.empty() && !busy_on_; });
}

void FileWriter::run() {
    if (on_start_) on_start_();
    for (;;) {
        Job j;
        {
            std::unique_lock<std::mutex> l(mu_);
            work_cv_.wait(l, [&] { return !q_.empty() || stop_; });
            if (q_.empty()) return;  // stopping, and everything is written
            j = std::move(q_.front());
            q_.pop_front();
            busy_ = j.path;
            busy_on_ = true;
        }
        const double t0 = now_ms();
        int err = 0;
        const bool ok = write_file_atomic(j.path, j.data, j.n, &err);
        if (j.done) j.done(ok, now_ms() - t0, err);  // (before busy_on_ is cleared: see write_pair)
        j.keep.reset();  // (a 20 MB savestate freed here, not on the emulator's thread)
        j.done = nullptr;  // (what it holds let go here too: write_pair's picture)
        {
            std::lock_guard<std::mutex> l(mu_);
            busy_on_ = false;
        }
        idle_cv_.notify_all();
    }
}

}  // namespace bananads
