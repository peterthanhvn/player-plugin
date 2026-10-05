#include "test_util.h"

#include "player_private.h"

int main(void) {
  PacketQueue queue;
  CHECK(packet_queue_init(&queue, NULL) == 0);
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

  /* A hard-cap flush must account for every packet already in the queue,
   * including the case where the incoming packet is itself a keyframe. */
  PlayerStatsCore stats = {0};
  atomic_store(&stats.enabled, PLAYER_STATS_DROP);
  PacketQueue capped;
  CHECK(packet_queue_init(&capped, &stats) == 0);
  packet_queue_start(&capped);
  capped.max_packets = 1;

  AVPacket *first = av_packet_alloc();
  AVPacket *second = av_packet_alloc();
  CHECK(first != NULL && second != NULL);
  CHECK(av_new_packet(first, 8) == 0);
  CHECK(av_new_packet(second, 8) == 0);
  first->flags = AV_PKT_FLAG_KEY;
  second->flags = AV_PKT_FLAG_KEY;
  CHECK(packet_queue_put(&capped, first) == 0);
  CHECK(packet_queue_put(&capped, second) == 0);
  CHECK(capped.nb_packets == 1);
  CHECK(atomic_load(&stats.drop_queue) == 1);

  av_packet_free(&first);
  av_packet_free(&second);
  packet_queue_destroy(&capped);

  /* A client H.264 IDR with missing server key metadata must be recovered
   * before the hard-cap path decides to skip the incoming packet. */
  PacketQueue detected;
  CHECK(packet_queue_init(&detected, NULL) == 0);
  packet_queue_start(&detected);
  detected.max_packets = 1;
  detected.key_probe_codec_id = AV_CODEC_ID_H264;

  AVPacket *non_key = av_packet_alloc();
  AVPacket *raw_idr = av_packet_alloc();
  CHECK(non_key != NULL && raw_idr != NULL);
  CHECK(av_new_packet(non_key, 8) == 0);
  CHECK(av_new_packet(raw_idr, 8) == 0);
  raw_idr->data[0] = 0;
  raw_idr->data[1] = 0;
  raw_idr->data[2] = 0;
  raw_idr->data[3] = 1;
  raw_idr->data[4] = 0x65; /* H.264 IDR, but no AV_PKT_FLAG_KEY metadata */

  CHECK(packet_queue_put(&detected, non_key) == 0);
  CHECK(packet_queue_put(&detected, raw_idr) == 0);
  CHECK(detected.nb_packets == 1);
  CHECK(detected.need_key == 0);

  AVPacket *detected_output = av_packet_alloc();
  CHECK(detected_output != NULL);
  CHECK(packet_queue_get(&detected, detected_output, 0, NULL) == 1);
  CHECK((detected_output->flags & AV_PKT_FLAG_KEY) != 0);

  av_packet_free(&non_key);
  av_packet_free(&raw_idr);
  av_packet_free(&detected_output);
  packet_queue_destroy(&detected);
  PacketQueue switching;
  CHECK(packet_queue_init(&switching, NULL) == 0);
  packet_queue_start(&switching);
  int serial_before = switching.serial;
  for (int i = 0; i < 3; ++i) {
    AVPacket *packet = av_packet_alloc();
    CHECK(av_new_packet(packet, 8) == 0);
    CHECK(packet_queue_put(&switching, packet) == 0);
    av_packet_free(&packet);
  }
  packet_queue_resync_to_key(&switching);
  CHECK(switching.nb_packets == 0 && switching.need_key == 1);
  CHECK(switching.serial == serial_before);
  AVPacket *key = av_packet_alloc();
  CHECK(av_new_packet(key, 8) == 0);
  key->flags = AV_PKT_FLAG_KEY;
  CHECK(packet_queue_put(&switching, key) == 0);
  packet_queue_resync_to_key(&switching);
  CHECK(switching.nb_packets == 1 && switching.need_key == 0);
  CHECK(switching.serial == serial_before);
  av_packet_free(&key);
  packet_queue_destroy(&switching);
  TEST_MAIN_END();
}
