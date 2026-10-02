#pragma once
#include <QObject>
#include <QMutex>
#include <QThreadPool>
#include <QTimer>
#include <QElapsedTimer>
#include <atomic>
#include <functional>
#include <map>
#include "player.h"

/* Process-wide Qt runtime owner. Created on the GUI thread, remains alive until
 * process exit; explicit shutdown finishes before QApplication is destroyed.
 * Workers may submit destruction and completion messages during Stopping. */
class PlayerManager : public QObject {
  Q_OBJECT
public:
  static PlayerManager *instance();
  bool stopping() const { return m_state.load()!=Running; }
  int state() const { return m_state.load(); }
  bool submitOpen(std::function<void()> work); // GUI thread
  Player *createPlayer();                     // managed worker only
  void destroyPlayer(Player *p,std::function<void()> beforeDestroy);
  void postResult(std::function<void()> result); // worker -> manager-owned mailbox
  void beginShutdown();                      // GUI thread, nonblocking
  void requestQuit();                        // GUI thread
  void installQuitHandler();                  // GUI thread, opt-in by application
signals:
  void shutdownRequested();
  void shutdownFinished();
protected:
  bool eventFilter(QObject *watched,QEvent *event) override;
private:
  enum State { Running=0, Stopping=1, Finalizing=2, Stopped=3 };
  PlayerManager();
  void submit(std::function<void()> work);
  void deliver(quint64 id);
  void checkShutdown();
  QThreadPool m_pool;
  QTimer m_timer;
  QElapsedTimer m_progress,m_finalizeRetry;
  std::atomic<int> m_state{Running},m_jobs{0},m_live{0};
  QMutex m_resultsLock;
  std::map<quint64,std::function<void()>> m_results;
  quint64 m_nextResult=0;
  bool m_quitRequested=false,m_quitHandlerInstalled=false;
  bool m_finishedEmitted=false;
};
