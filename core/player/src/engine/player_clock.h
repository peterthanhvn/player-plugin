#ifndef PLAYER_CLOCK_H
#define PLAYER_CLOCK_H

typedef struct Clock Clock;

double get_clock(Clock *clock);
void set_clock_at(Clock *clock, double pts, int serial, double time);
void set_clock(Clock *clock, double pts, int serial);
void set_clock_speed(Clock *clock, double speed);
void init_clock(Clock *clock, int *queue_serial);
void sync_clock_to_slave(Clock *clock, Clock *slave);

#endif
