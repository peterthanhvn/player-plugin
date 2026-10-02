#include "playermanager.h"
#include <QCoreApplication>
#include <QGuiApplication>
#include <QThread>
#include <QEvent>
#include <QDebug>

PlayerManager *PlayerManager::instance() {
  static PlayerManager *manager=new PlayerManager;
  return manager;
}
PlayerManager::PlayerManager() {
  Q_ASSERT(qApp && QThread::currentThread()==qApp->thread());
  m_pool.setMaxThreadCount(8);
  m_pool.setExpiryTimeout(0);
  m_timer.setInterval(50);
  connect(&m_timer,&QTimer::timeout,this,&PlayerManager::checkShutdown);
}
void PlayerManager::submit(std::function<void()> work) {
  ++m_jobs;
  m_pool.start([this,work=std::move(work)]() mutable {
    work();
    /* Captures can own the final Player reference and enqueue a destroy job.
     * Drop them BEFORE publishing completion of this job. */
    work={};
    --m_jobs;
  });
}
bool PlayerManager::submitOpen(std::function<void()> work) {
  Q_ASSERT(QThread::currentThread()==thread());
  if(stopping())return false;
  submit([this,work=std::move(work)] { if(!stopping())work(); });
  return true;
}
Player *PlayerManager::createPlayer() {
  if(stopping())return nullptr;
  Player *p=player_create();
  if(p)++m_live;
  return p;
}
void PlayerManager::destroyPlayer(Player *p,std::function<void()> beforeDestroy) {
  if(!p)return;
  submit([this,p,beforeDestroy=std::move(beforeDestroy)] {
    qInfo()<<"[player-manager] destroy begin"<<p;
    beforeDestroy();
    player_destroy(p);
    --m_live;
    qInfo()<<"[player-manager] destroy complete"<<p;
  });
}
void PlayerManager::postResult(std::function<void()> result) {
  quint64 id;
  {
    QMutexLocker guard(&m_resultsLock);
    if(stopping())return; // result releases outside the lock
    id=++m_nextResult;
    m_results.emplace(id,std::move(result));
  }
  // Only an id is queued to Qt: Player ownership stays in the cancellable map.
  QMetaObject::invokeMethod(this,[this,id]{deliver(id);},Qt::QueuedConnection);
}
void PlayerManager::deliver(quint64 id) {
  std::function<void()> result;
  {
    QMutexLocker guard(&m_resultsLock);
    auto it=m_results.find(id);
    if(it==m_results.end())return;
    result=std::move(it->second);
    m_results.erase(it);
  }
  if(!stopping())result();
}
void PlayerManager::beginShutdown() {
  Q_ASSERT(QThread::currentThread()==thread());
  int expected=Running;
  if(!m_state.compare_exchange_strong(expected,Stopping))return;
  qInfo()<<"[player-manager] shutdown begin";
  player_global_request_shutdown();
  // Drop queued results without holding a lock: their deleters submit jobs.
  std::map<quint64,std::function<void()>> discarded;
  {
    QMutexLocker guard(&m_resultsLock);
    discarded.swap(m_results);
  }
  discarded.clear();
  emit shutdownRequested();
  m_progress.start();
  m_timer.start();
  checkShutdown();
}
void PlayerManager::checkShutdown() {
  qInfo()<<"[player-manager] shutdown complete1 state="<<m_state.load()
            <<"native="<<m_live.load()<<"jobs="<<m_jobs.load();
  if(m_state.load()==Stopped) {
    if(m_jobs.load()!=0 || !m_pool.waitForDone(0))return;
    if(!m_finishedEmitted) {
      m_finishedEmitted=true;
      m_timer.stop();
      qInfo()<<"[player-manager] shutdown complete";
      emit shutdownFinished();
      if(m_quitRequested)QCoreApplication::quit();
    }
    return;
  }
  if(m_progress.elapsed()>=5000) {
    qWarning()<<"[player-manager] shutdown waiting state="<<m_state.load()
              <<"native="<<m_live.load()<<"jobs="<<m_jobs.load();
    m_progress.restart();
  }
  if(m_state.load()!=Stopping || m_jobs.load()!=0 || m_live.load()!=0)return;
  // The final worker wrapper may still be returning after decrementing jobs.
  if(!m_pool.waitForDone(0))return; // nonblocking
  if(m_finalizeRetry.isValid() && m_finalizeRetry.elapsed()<1000)return;
  m_finalizeRetry.start();
  m_state.store(Finalizing);
  submit([this] {
    qInfo()<<"[player-manager] global deinit begin";
    int rc=player_global_try_deinit();
    if(rc==0) {
      qInfo()<<"[player-manager] global deinit complete";
      m_state.store(Stopped);
    } else {
      qWarning()<<"[player-manager] deinit pending (external Player or log writer), result="<<rc;
      m_state.store(Stopping);
    }
  });
}
void PlayerManager::requestQuit() {
  m_quitRequested=true;
  if(m_finishedEmitted)QCoreApplication::quit();
  else beginShutdown();
}
void PlayerManager::installQuitHandler() {
  if(m_quitHandlerInstalled)return;
  m_quitHandlerInstalled=true;
  qApp->installEventFilter(this);
  if(auto *gui=qobject_cast<QGuiApplication*>(qApp)) {
    gui->setQuitOnLastWindowClosed(false);
    connect(gui,&QGuiApplication::lastWindowClosed,this,&PlayerManager::requestQuit);
  }
}
bool PlayerManager::eventFilter(QObject *watched,QEvent *event) {
  if(watched==qApp && event->type()==QEvent::Quit && !m_finishedEmitted) {
    requestQuit();
    return true;
  }
  return QObject::eventFilter(watched,event);
}
extern "C" {
Q_DECL_EXPORT int player_plugin_install_shutdown_handler() {
  if(!qApp || QThread::currentThread()!=qApp->thread())return -1;
  PlayerManager::instance()->installQuitHandler();
  return 0;
}
Q_DECL_EXPORT int player_plugin_request_quit() {
  if(!qApp || QThread::currentThread()!=qApp->thread())return -1;
  PlayerManager::instance()->requestQuit();
  return 0;
}
Q_DECL_EXPORT int player_plugin_begin_shutdown() {
  if(!qApp || QThread::currentThread()!=qApp->thread())return -1;
  PlayerManager::instance()->beginShutdown();
  return 0;
}
Q_DECL_EXPORT int player_plugin_shutdown_state() {
  if(!qApp || QThread::currentThread()!=qApp->thread())return -1;
  return PlayerManager::instance()->state();
}
}
