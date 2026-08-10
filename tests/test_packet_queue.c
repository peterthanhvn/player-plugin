#include "test_util.h"

#include "player_internal.h"

int main(void) {
  PacketQueue queue;
  CHECK(packet_queue_init(&queue) == 0);
  CHECK(queue.abort_request == 1);

  packet_queue_start(&queue);
  CHECK(queue.abort_request == 0);
  CHECK(queue.serial == 1);

  AVPacket *input = av_packet_alloc();
  CHECK(input != NULL);
  CHECK(av_new_packet(input, 16) == 0);
  input->stream_index = 2;
  input->pts = 1234;
  input->flags = AV_PKT_FLAG_KEY;
  CHECK(packet_queue_put(&queue, input) == 0);
  CHECK(input->data == NULL); /* queue takes ownership */
  CHECK(queue.nb_packets == 1);

  AVPacket *output = av_packet_alloc();
  int serial = 0;
  CHECK(packet_queue_get(&queue, output, 0, &serial) == 1);
  CHECK(serial == queue.serial);
  CHECK(output->stream_index == 2);
  CHECK(output->pts == 1234);
  CHECK(queue.nb_packets == 0);

  packet_queue_abort(&queue);
  CHECK(packet_queue_get(&queue, output, 0, &serial) < 0);

  av_packet_free(&input);
  av_packet_free(&output);
  packet_queue_destroy(&queue);
  TEST_MAIN_END();
}
