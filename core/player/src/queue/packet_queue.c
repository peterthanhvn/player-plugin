
#include "player_private.h"

/* Find a random-access NAL in an Annex-B access unit. This is intentionally
 * called only while overflow recovery needs a usable keyframe.
 * H.264: IDR type 5. H.265: IRAP types 16..21 (BLA, IDR, CRA). */
static int annexb_contains_key_nal(const uint8_t *data, size_t size,
                                   enum AVCodecID codec_id) {
  if (!data || size < 4)
    return 0;

  for (size_t i = 0; i + 3 < size; i++) {
    size_t header_offset = 0;

    if (i + 4 < size && data[i] == 0 && data[i + 1] == 0 &&
        data[i + 2] == 0 && data[i + 3] == 1) {
      header_offset = i + 4;
    } else if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1) {
      header_offset = i + 3;
    } else {
      continue;
    }

    if (header_offset < size) {
      if (codec_id == AV_CODEC_ID_H264 &&
          (data[header_offset] & 0x1f) == 5)
        return 1;

      if (codec_id == AV_CODEC_ID_HEVC && header_offset + 1 < size) {
        int nal_type = (data[header_offset] >> 1) & 0x3f;
        if (nal_type >= 16 && nal_type <= 21)
          return 1;
      }
    }
  }

  return 0;
}

/* Promote a real random-access NAL to FFmpeg's packet key flag. The server
 * metadata remains the fast path; payload inspection is called only while
 * overflow recovery actually needs a keyframe. */
static int packet_queue_detect_key(PacketQueue *q, AVPacket *pkt) {
  if (pkt->flags & AV_PKT_FLAG_KEY)
    return 1;
  if (q->key_probe_codec_id == AV_CODEC_ID_NONE)
    return 0;
  if (!annexb_contains_key_nal(pkt->data, pkt->size,
                               q->key_probe_codec_id))
    return 0;
  pkt->flags |= AV_PKT_FLAG_KEY;
  return 1;
}

static int packet_queue_put_private(PacketQueue *q, AVPacket *pkt) {
  MyAVPacketList pkt1;
  int ret;

  if (q->abort_request)
    return -1;

  pkt1.pkt = pkt;
  pkt1.serial = q->serial;

  ret = av_fifo_write(q->pkt_list, &pkt1, 1);
  if (ret < 0)
    return ret;

  q->nb_packets++;
  q->put_count++;
  q->size += pkt1.pkt->size + sizeof(pkt1);
  q->duration += pkt1.pkt->duration;
  ffp_cond_signal(q->cond);
  return 0;
}

/* Caller must hold q->mutex. */
static void packet_queue_flush_locked(PacketQueue *q) {
  MyAVPacketList pkt1;

  while (av_fifo_read(q->pkt_list, &pkt1, 1) >= 0)
    av_packet_free(&pkt1.pkt);
  q->nb_packets = 0;
  q->size = 0;
  q->duration = 0;
  q->serial++;
  q->need_key = 0;
}

/* Caller must hold q->mutex. Frees every packet queued before the newest
 * keyframe, so what remains starts at a point the decoder can resync on.
 *
 * KHONG bump q->serial — day la bai hoc tu log8.
 *
 * Ban truoc co `q->serial++` de ep decoder goi avcodec_flush_buffers(). Nhung
 * serial doi con keo theo mot he qua dat hon nhieu: video_thread coi
 * `last_serial != viddec.pkt_serial` la tin hieu phai DUNG LAI TOAN BO filter
 * graph (avfilter_graph_free + alloc + configure_video_filters). Log8 do duoc
 * 148 lan nhay GOP => 148 lan dung lai filter graph, va thoi gian do nam giua
 * decode_end va phan do sink nen khong counter nao thay: total=1921ms trong khi
 * decode+sink+queue chi 503ms. fps tut tu 32 (log6/7) xuong 1-2.
 *
 * Ma cai flush do von khong can thiet: diem resync LA keyframe (IDR), tu chua,
 * khong tham chieu frame nao da bi bo. Decoder nuot duoc ngay. player-sample
 * cung khong bump serial gi ca.
 *
 * Bo bump => khong dung lai filter graph, khong vut pictq, va cung khong con
 * phai re-stamp survivor (chung giu nguyen serial dang khop voi q->serial).
 *
 * Returns the number of packets dropped, or -1 if the queue holds no usable
 * resync point (nothing was touched in that case). */
static int packet_queue_drop_to_last_key_locked(PacketQueue *q) {
  MyAVPacketList pkt1;
  size_t nb = av_fifo_can_read(q->pkt_list);
  int last_key = -1;
  int dropped = 0;

  for (size_t i = 0; i < nb; i++) {
    if (av_fifo_peek(q->pkt_list, &pkt1, 1, i) < 0)
      break;
    if (pkt1.pkt->data && (pkt1.pkt->flags & AV_PKT_FLAG_KEY))
      last_key = (int)i;
  }

  /* No keyframe, or the only one is already at the head — dropping the prefix
   * would free nothing, so let the caller fall back to a full flush. */
  if (last_key <= 0)
    return -1;

  while (dropped < last_key && av_fifo_read(q->pkt_list, &pkt1, 1) >= 0) {
    q->nb_packets--;
    q->size -= pkt1.pkt->size + sizeof(pkt1);
    q->duration -= pkt1.pkt->duration;
    av_packet_free(&pkt1.pkt);
    dropped++;
  }

  /* Da bo mot doan giua dong => DPB cua decoder khong con hop le. Bao no flush
   * truoc khi giai ma tiep.
   *
   * Khong the tin "diem resync la keyframe nen tu chua": khong flush thi
   * decoder van giu reference cu va bao thieu ref o cac POC DUONG (do duoc
   * POC 171..203 ngay sau mot lan nhay GOP) => hinh xuoc. */
  q->pending_flush = 1;
  av_log(NULL, AV_LOG_DEBUG,
         "packet_queue_drop_to_last_key_locked: dropped %d packets, "
         "next packet is keyframe\n",
         dropped);
  if (q->stats)
    stats_drop_n(q->stats, STATS_DROP_QUEUE, dropped);
  return dropped;
}

/* Lay va xoa co pending_flush. Doc duoi mutex vi no duoc dat tu thread khac. */
int packet_queue_take_flush(PacketQueue *q) {
  int f;
  ffp_mutex_lock(q->mutex);
  f = q->pending_flush;
  q->pending_flush = 0;
  ffp_mutex_unlock(q->mutex);
  return f;
}

/* Caller must hold q->mutex. Applies the overflow policy for live sources.
 *
 * This never blocks the producer. The producer is a socket read thread: making
 * it wait stalls recv(), which backs the server's send queue up until it drops
 * the client. The overflow is absorbed here instead — the oldest GOP is
 * discarded so playback jumps forward to the newest keyframe already queued.
 * If nothing in the queue can serve as a resync point, the queue is emptied and
 * incoming packets are skipped until the next keyframe: feeding the decoder a
 * stream it cannot start on only produces garbage.
 *
 * Returns 1 when the packet must be skipped, 0 when it may be queued. */
static int packet_queue_overflow_locked(PacketQueue *q, AVPacket *pkt) {
  int is_key = !!(pkt->flags & AV_PKT_FLAG_KEY);

  if (q->max_packets <= 0)
    return 0;

  /* Null packets are the end-of-stream marker (packet_queue_put_nullpacket):
   * never skip them or the decoder would never drain. */
  if (!pkt->data)
    return 0;

  /* Do TOC DO PACKET VE. PHAI dat truoc MOI loi thoat som ben duoi, dac biet
   * la cong need_key.
   *
   * Ban truoc dat no sau cong do va tao ra mot vong xoay: luong nao roi vao chu
   * ky flush-va-doi thi phan lon packet bi chan o need_key va khong duoc dem =>
   * do ra 15 pkt/s thay vi 60 => cap tut ve san 20 => nong hon => flush nhieu
   * hon => dem duoc it hon nua. log15: 28 cua so do ra cap=20 (15 pkt/s) canh
   * 26 cua so do dung cap=53 (60 pkt/s), va 101 dong STALL.
   *
   * Dem o day thi moi packet ve deu duoc tinh, ke ca packet sap bi vut — dung
   * la cai ta can, vi ta dang do TOC DO NGUON chu khong phai toc do tieu thu.
   *
   * KHONG tin metadata: server client-source bao fps=0 va frame_rate=0/0 nen
   * av_guess_frame_rate() vo dung (log14: doan nham 30fps cho stream 60fps =>
   * cap 27 packet = 0.45s => 620 dong STALL). */
  {
    int64_t now = av_gettime_relative();
    if (q->rate_t0 == 0)
      q->rate_t0 = now;
    q->rate_count++;
    if (now - q->rate_t0 >= 1000000) {
      q->pkt_rate = q->rate_count * 1000000.0 / (double)(now - q->rate_t0);
      q->rate_t0 = now;
      q->rate_count = 0;
    }
  }

  /* Resyncing: normally discard packets until a keyframe arrives. Do not
   * remain stuck forever when the source does not propagate the key flag. */
  if (q->need_key) {
    if (!is_key)
      is_key = packet_queue_detect_key(q, pkt);
    if (is_key) {
      q->need_key = 0;
    } else if (q->need_key < VIDEOQ_MAX_KEY_WAIT_PACKETS) {
      q->need_key++;
      return 1;
    } else {
      q->need_key = 0;
    }
  }

  /* TRAN BO NHO — loi thoat cuoi cung, khong phai co che dieu khien do tre.
   * Vi nhanh du phong ben duoi khong con xoa queue, queue co the vuot cap khi
   * chua co keyframe de resync; dieu do la co y va bi han che tu nhien boi
   * khoang cach keyframe. Nhung neu nguon khong bao gio gui keyframe thi van
   * phai co chan cung. Chi den nguong nay moi chap nhan gia dung hinh 1 GOP. */
  if (q->nb_packets >= q->max_packets) {
    const int dropped = q->nb_packets;
    packet_queue_flush_locked(q);
    if (q->stats)
      stats_drop_n(q->stats, STATS_DROP_QUEUE, dropped);
    if (!is_key)
      is_key = packet_queue_detect_key(q, pkt);
    if (!is_key) {
      q->need_key = 1;
      return 1;
    }
    return 0;
  }

  /* Quy tran do tre (giay) thanh so packet bang toc do vua do o tren: packet
   * ve deu dan theo thoi gian thuc, nen N packet dang xep hang = N / rate giay
   * noi dung dang cho.
   *
   * Chua do xong cua so dau tien thi chua chan gi ca — thoi gian do la 1 giay,
   * ngan hon nhieu so voi luc queue kip phinh den muc dang lo. */
  if (q->pkt_rate <= 0.0)
    return 0;

  {
    int cap = (int)(q->pkt_rate * VIDEOQ_MAX_LATENCY_S);
    if (cap < VIDEOQ_MIN_PACKETS)
      cap = VIDEOQ_MIN_PACKETS;
    if (q->nb_packets < cap)
      return 0;
  }

  if (packet_queue_drop_to_last_key_locked(q) >= 0)
    return 0;

  /* The latency target has been reached, but no queued packet carries usable
   * key metadata. Probe only the current packet from this point onward. Once
   * an IDR/IRAP arrives it is enqueued with AV_PKT_FLAG_KEY, allowing the next
   * call to drop the old GOP without ever reaching the 300-packet hard cap. */
  if (!is_key)
    packet_queue_detect_key(q, pkt);

  /* Khong co keyframe thu 2 trong queue => KHONG lam gi ca.
   *
   * Ban truoc o day xoa sach queue va bat need_key. Do la lua chon te nhat:
   * no vut ca noi dung DANG GIAI MA DUOC de doi lay man hinh dung im, va thoi
   * gian dung im bang dung mot GOP — tuc do CAMERA quyet dinh, khong phai ta.
   * Do duoc cap=26 voi GOP=139: queue vuot cap, khong co keyframe thu 2, xoa
   * sach => STALL 7 giay lien, vq=0 suot.
   *
   * Cap la MUC TIEU do tre, khong phai rang buoc cung. Chua resync duoc thi
   * chiu them do tre van hon lam den man hinh: de queue vuot cap, video chay
   * lien tuc, va ngay khi keyframe ke tiep ve thi drop_to_last_key o tren keo
   * do tre tut lai. Khong resync duoc la gioi han cua NOI DUNG, khong phai cua
   * thuat toan.
   *
   * Truong hop duy nhat con phai xoa sach la cham tran bo nho, xu ly o dau ham. */
  return 0;
}

int packet_queue_put(PacketQueue *q, AVPacket *pkt) {
  AVPacket *pkt1;
  int ret, skip;

  pkt1 = av_packet_alloc();
  if (!pkt1) {
    av_packet_unref(pkt);
    return -1;
  }
  av_packet_move_ref(pkt1, pkt);

  ffp_mutex_lock(q->mutex);
  skip = packet_queue_overflow_locked(q, pkt1);
  if (skip && q->stats)
    stats_drop(q->stats, STATS_DROP_QUEUE);
  ret = skip ? 0 : packet_queue_put_private(q, pkt1);
  ffp_mutex_unlock(q->mutex);

  /* Skipped on purpose — the packet was consumed, so this is not a failed
   * enqueue and the caller must not treat it as an error. */
  if (skip || ret < 0)
    {
      av_packet_free(&pkt1);
    }

  return ret;
}

int packet_queue_put_nullpacket(PacketQueue *q, AVPacket *pkt,
                                int stream_index) {
  pkt->stream_index = stream_index;
  return packet_queue_put(q, pkt);
}

int packet_queue_init(PacketQueue *q, PlayerStatsCore *stats) {
  memset(q, 0, sizeof(PacketQueue));
  q->stats = stats;
  q->pkt_list =
      av_fifo_alloc2(1, sizeof(MyAVPacketList), AV_FIFO_FLAG_AUTO_GROW);
  if (!q->pkt_list)
    return AVERROR(ENOMEM);
  q->mutex = ffp_mutex_create();
  if (!q->mutex) {
    av_log(NULL, AV_LOG_FATAL, "ffp_mutex_create(): %s\n", ffp_get_error());
    av_fifo_freep2(&q->pkt_list);
    return AVERROR(ENOMEM);
  }
  q->cond = ffp_cond_create();
  if (!q->cond) {
    av_log(NULL, AV_LOG_FATAL, "ffp_cond_create(): %s\n", ffp_get_error());
    ffp_mutex_destroy(q->mutex);
    q->mutex = NULL;
    av_fifo_freep2(&q->pkt_list);
    return AVERROR(ENOMEM);
  }
  q->abort_request = 1;
  return 0;
}

void packet_queue_flush(PacketQueue *q) {
  if (!q || !q->mutex)
    return;
  ffp_mutex_lock(q->mutex);
  packet_queue_flush_locked(q);
  ffp_mutex_unlock(q->mutex);
}

void packet_queue_destroy(PacketQueue *q) {
  if (!q)
    return;
  packet_queue_flush(q);
  av_fifo_freep2(&q->pkt_list);
  if (q->mutex)
    ffp_mutex_destroy(q->mutex);
  if (q->cond)
    ffp_cond_destroy(q->cond);
  memset(q, 0, sizeof(*q));
}

void packet_queue_abort(PacketQueue *q) {
  if (!q || !q->mutex)
    return;
  ffp_mutex_lock(q->mutex);
  q->abort_request = 1;
  if (q->cond)
    ffp_cond_signal(q->cond);
  ffp_mutex_unlock(q->mutex);
}

void packet_queue_start(PacketQueue *q) {
  ffp_mutex_lock(q->mutex);
  q->abort_request = 0;
  q->serial++;

  /* Trang thai do luong thuoc ve MOT stream, khong duoc mang sang stream khac.
   *
   * player_open() thi an toan (stream_close -> packet_queue_destroy ->
   * packet_queue_init memset sach), nhung player_reopen() KHONG init lai
   * queue — no chi goi packet_queue_start roi chay lai read_thread. Neu khong
   * xoa o day thi doi sang URL khac fps se dung toc do cua URL cu de tinh cap
   * trong ~1 giay dau, va need_key con sot lai co the chan packet cua stream
   * moi ngay tu cua. */
  q->rate_t0 = 0;
  q->rate_count = 0;
  q->pkt_rate = 0.0;
  q->pending_flush = 0;
  q->need_key = 0;

  ffp_mutex_unlock(q->mutex);
}

/* return < 0 if aborted, 0 if no packet and > 0 if packet. */
int packet_queue_get(PacketQueue *q, AVPacket *pkt, int block, int *serial) {
  MyAVPacketList pkt1;
  int ret;

  ffp_mutex_lock(q->mutex);

  for (;;) {
    if (q->abort_request) {
      ret = -1;
      break;
    }

    if (av_fifo_read(q->pkt_list, &pkt1, 1) >= 0) {
      q->nb_packets--;
      q->size -= pkt1.pkt->size + sizeof(pkt1);
      q->duration -= pkt1.pkt->duration;
      av_packet_move_ref(pkt, pkt1.pkt);
      if (serial)
        *serial = pkt1.serial;
      av_packet_free(&pkt1.pkt);
      ret = 1;
      break;
    } else if (!block) {
      ret = 0;
      break;
    } else {
      ffp_cond_wait(q->cond, q->mutex);
    }
  }
  ffp_mutex_unlock(q->mutex);
  return ret;
}

/* Rebuilt decoder must resume from a keyframe without changing serial. */
void packet_queue_resync_to_key(PacketQueue *q) {
  if (!q || !q->mutex)
    return;
  ffp_mutex_lock(q->mutex);
  MyAVPacketList first;
  if (av_fifo_peek(q->pkt_list, &first, 1, 0) >= 0 &&
      first.pkt->data && (first.pkt->flags & AV_PKT_FLAG_KEY)) {
    q->need_key = 0;
  } else if (packet_queue_drop_to_last_key_locked(q) < 0) {
    MyAVPacketList packet;
    while (av_fifo_read(q->pkt_list, &packet, 1) >= 0)
      av_packet_free(&packet.pkt);
    q->nb_packets = q->size = 0;
    q->duration = 0;
    q->need_key = 1;
  }
  ffp_mutex_unlock(q->mutex);
}
