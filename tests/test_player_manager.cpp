#include "playermanager.h"
#include "playerhandle.h"
#include <QGuiApplication>
#include <QWindow>
#include <QSemaphore>
#include <QTimer>
#include <QDebug>
#include <memory>
#include <vector>
int main(int argc,char **argv) {
  QGuiApplication app(argc,argv);
  auto *manager=PlayerManager::instance();
  QString mode=argc>1 ? argv[1] : "queued";
  QSemaphore ready,release;
  bool delivered=false,finished=false,timedOut=false;
  std::shared_ptr<Player> held;
  std::vector<std::unique_ptr<PlayerHandle>> handles;
  QObject::connect(manager,&PlayerManager::shutdownFinished,&app,[&] {
    finished=true; app.quit();
  });
  QTimer::singleShot(8000,&app,[&]{timedOut=true;app.exit(2);});
  auto make=[&] {
    return std::shared_ptr<Player>(manager->createPlayer(),[&](Player*p) {
      manager->destroyPlayer(p,[]{});
    });
  };
  if(mode=="queued" || mode=="inflight" || mode=="held") {
    manager->submitOpen([&] {
      auto p=make();
      if(!p)qFatal("create failed");
      if(mode=="held")held=p;
      if(mode=="inflight") {
        ready.release();
        if(!release.tryAcquire(1,4000))qFatal("release timeout");
      }
      manager->postResult([&,p]{delivered=true;});
      if(mode!="inflight")ready.release();
    });
    if(!ready.tryAcquire(1,4000))return 3;
    manager->beginShutdown(); manager->beginShutdown();
    if(manager->submitOpen([]{}))return 4;
    if(mode=="inflight")QTimer::singleShot(100,&app,[&]{release.release();});
    if(mode=="held")QTimer::singleShot(200,&app,[&] {
      if(finished)qFatal("deinitialized while a Player reference was retained");
      held.reset();
    });
  } else if(mode=="handles") {
    for(int i=0;i<24;++i) {
      auto h=std::make_unique<PlayerHandle>();
      PlayerOpenRequest request;
      h->open(request); handles.push_back(std::move(h));
    }
    QTimer::singleShot(30,&app,[&] {manager->beginShutdown();});
  } else if(mode=="quit") {
    manager->installQuitHandler();
    QTimer::singleShot(0,&app,&QCoreApplication::quit);
  } else if(mode=="window") {
    manager->installQuitHandler();
    auto *window=new QWindow;
    window->show();
    QTimer::singleShot(50,window,&QWindow::close);
  } else return 5;
  int rc=app.exec();
  handles.clear();
  if(rc || timedOut || !finished || delivered || manager->state()!=3)return 1;
  qInfo()<<"manager scenario PASS"<<mode;
  return 0;
}
