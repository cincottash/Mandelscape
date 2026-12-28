// A movie written on a thread of its own: frames are handed over and encoded meanwhile, so neither the window nor
// the graphics card waits for the encoder (MP4, WebP and GIF encoding take longer than a frame's computing).
// The writer (MovieWriter) is made, used and closed on that thread: Windows' video encoder wants one thread.
#pragma once

#include "MovieWriter.h"

#include <QImage>
#include <QString>

#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>

class MovieSink {
public:
    // Null with a reason when the movie can't be started (the writer opens before this returns).
    // `live`: see MovieWriter::create.
    static std::unique_ptr<MovieSink> create(MovieWriter::Format f, const QString& path, int w, int h, int fps, QString* error,
                                             bool live = false);
    ~MovieSink();   // stops at once; finish() first to keep the movie
    MovieSink(const MovieSink&) = delete;
    MovieSink& operator=(const MovieSink&) = delete;

    // Hands a frame over: it fills `repeat` frames of the movie (a live recording repeats a frame when the screen
    // was slower than the movie). Any size: it is scaled to the movie's on the writer's thread. False once the
    // writer has failed (finish() then gives the reason).
    bool add(const QImage& frame, int repeat = 1);
    // While more than `max` frames wait, the frame handed over last fills `repeat` more frames instead of a new one
    // being queued. For live recording: the movie keeps its length when the encoder falls behind. True if merged.
    bool addOrRepeatLast(const QImage& frame, int repeat, int max);
    // Blocks while more than `max` frames wait (an offline render, which shouldn't run far ahead of the encoder).
    void waitForRoom(int max);
    bool failed() const;           // the writer stopped (a full disk...); finish() gives the reason
    int picturesSkipped() const;  // left out by addOrRepeatLast: the encoder was behind and the one before stayed
    int framesWritten() const;
    int pending() const;   // frames handed over and not yet written
    int width() const { return m_w; }
    int height() const { return m_h; }
    // Writes what's left and closes the file. False with the reason if anything failed.
    bool finish(QString* error);

private:
    MovieSink() = default;
    void run(MovieWriter::Format f, QString path, int fps, bool live);

    int m_w = 0, m_h = 0;
    std::thread m_thread;
    mutable std::mutex m_mutex;
    std::condition_variable m_wake, m_room, m_opened;
    struct Item { QImage image; int repeat; };
    std::deque<Item> m_queue;
    bool m_finishing = false, m_stop = false, m_failed = false, m_done = false;
    int m_openState = 0;   // 0 opening, 1 open, -1 failed
    int m_written = 0, m_skipped = 0;
    QString m_error;
};
