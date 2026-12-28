#include "MovieSink.h"

std::unique_ptr<MovieSink> MovieSink::create(MovieWriter::Format f, const QString& path, int w, int h, int fps, QString* error,
                                             bool live)
{
    std::unique_ptr<MovieSink> s(new MovieSink);
    s->m_w = w;
    s->m_h = h;
    s->m_thread = std::thread([p = s.get(), f, path, fps, live] { p->run(f, path, fps, live); });
    std::unique_lock<std::mutex> lock(s->m_mutex);
    s->m_opened.wait(lock, [&] { return s->m_openState != 0; });
    if (s->m_openState < 0) {
        if (error) *error = s->m_error;
        lock.unlock();
        s->m_thread.join();
        return nullptr;
    }
    return s;
}

MovieSink::~MovieSink()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_stop = true;
        m_queue.clear();
    }
    m_wake.notify_all();
    m_room.notify_all();
    if (m_thread.joinable()) m_thread.join();
}

void MovieSink::run(MovieWriter::Format f, QString path, int fps, bool live)
{
    QString err;
    std::unique_ptr<MovieWriter> writer = MovieWriter::create(f, path, m_w, m_h, fps, &err, live);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_openState = writer ? 1 : -1;
        if (!writer) m_error = err;
    }
    m_opened.notify_all();
    if (!writer) return;
    for (;;) {
        Item item;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_wake.wait(lock, [&] { return m_stop || m_finishing || !m_queue.empty(); });
            if (m_stop) break;
            if (m_queue.empty()) {   // finishing, and everything is written
                lock.unlock();
                QString e;
                const bool ok = writer->finish(&e);
                writer.reset();
                lock.lock();
                if (!ok && !m_failed) {
                    m_failed = true;
                    m_error = e;
                }
                m_done = true;
                m_room.notify_all();
                return;
            }
            item = std::move(m_queue.front());
            m_queue.pop_front();
        }
        m_room.notify_all();
        QImage img = item.image;
        if (img.size() != QSize(m_w, m_h)) img = img.scaled(m_w, m_h, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        img = img.convertToFormat(QImage::Format_RGB32);
        for (int i = 0; i < item.repeat; ++i) {
            QString e;
            if (!writer->add(img, &e)) {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_failed = true;
                m_error = e;
                m_stop = true;
                m_queue.clear();
                break;
            }
            std::lock_guard<std::mutex> lock(m_mutex);
            ++m_written;
        }
    }
    writer.reset();   // stopped: the half-written file is the caller's to remove
    std::lock_guard<std::mutex> lock(m_mutex);
    m_done = true;
    m_room.notify_all();
}

bool MovieSink::add(const QImage& frame, int repeat)
{
    if (repeat < 1) return true;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_failed || m_stop) return false;
        m_queue.push_back({frame, repeat});
    }
    m_wake.notify_one();
    return true;
}

bool MovieSink::addOrRepeatLast(const QImage& frame, int repeat, int max)
{
    if (repeat < 1) return false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_failed || m_stop) return false;
        if (int(m_queue.size()) > max && !m_queue.empty()) {
            m_queue.back().repeat += repeat;
            ++m_skipped;
            return true;
        }
        m_queue.push_back({frame, repeat});
    }
    m_wake.notify_one();
    return false;
}

void MovieSink::waitForRoom(int max)
{
    std::unique_lock<std::mutex> lock(m_mutex);
    m_room.wait(lock, [&] { return m_failed || m_stop || m_done || int(m_queue.size()) <= max; });
}

int MovieSink::pending() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return int(m_queue.size());
}

bool MovieSink::failed() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_failed;
}

int MovieSink::picturesSkipped() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_skipped;
}

int MovieSink::framesWritten() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_written;
}

bool MovieSink::finish(QString* error)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_finishing = true;
    }
    m_wake.notify_all();
    if (m_thread.joinable()) m_thread.join();
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_failed && error) *error = m_error;
    return !m_failed;
}
