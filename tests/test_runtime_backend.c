#include "player.h"
#include "player_sync.h"
#include <stdio.h>
static Player *players[5];
static uint64_t seq[5];
static int failures;
#define CHECK(x) do{if(!(x)){printf("FAIL line %d: %s\n",__LINE__,#x);++failures;}}while(0)
static int hardware_count(void) {
 int count=0;
 for(int i=0;i<5;++i)if(players[i])count+=player_is_hardware_decode_active(players[i]);
 return count;
}
static void drain(int ms) {
 int64_t end=player_tick_ms()+ms;
 while(player_tick_ms()<end) {
  for(int i=0;i<5;++i) if(players[i]) {
   PlayerFrame*f=NULL;
   if(player_acquire_frame(players[i],seq[i],&f)){
    PlayerFrameInfo info;player_frame_info(f,&info);seq[i]=info.seq;player_frame_release(f);
   }
  }
  player_sleep_ms(10);
 }
}
int main(int argc,char**argv) {
 if(argc!=2){puts("usage: test_runtime_backend <local-h264-file>");return 2;}
 player_global_init();player_log_set_console_enabled(1);
 CHECK(player_request_decode_backend(NULL,1)<0);
 for(int i=0;i<5;++i){
  players[i]=player_create();if(!players[i]){++failures;goto done;}
  CHECK(player_request_decode_backend(players[i],1)<0);
  player_set_decode_mode(players[i],PLAYER_DECODE_MODE_AUTO);
  player_set_output_size(players[i],640,360);
  CHECK(player_open(players[i],argv[1],0,PLAYER_SOURCE_AUTO,URL_SOURCE_LIVE)==0);
 }
 drain(2000);
 CHECK(hardware_count()==4);
 int sw=-1;
 for(int i=0;i<5;++i){CHECK(seq[i]>0);if(!player_is_hardware_decode_active(players[i]))sw=i;}
 if(sw<0)goto done;
 uint64_t before=seq[sw];
 /* Requires a healthy GPU; deterministic pressure cases live in policy tests. */
 for(int i=0;i<20 && hardware_count()!=5;++i)drain(1000);
 CHECK(hardware_count()==5);
 CHECK(seq[sw]>before);
 puts("AUTO CPU -> GPU beyond initial four slots");
 CHECK(player_request_decode_backend(players[sw],0)==0);
 drain(3000);
 CHECK(!player_is_hardware_decode_active(players[sw]));
 before=seq[sw];drain(1000);
 CHECK(seq[sw]>before);
 CHECK(hardware_count()==4);
 puts("GPU -> CPU confirmed; cooldown prevents immediate re-promotion");
done:
 for(int i=0;i<5;++i)if(players[i])player_destroy(players[i]);
 player_global_deinit();
 printf("runtime backend failures=%d\n",failures);
 return failures?1:0;
}
