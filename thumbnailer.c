#define _XOPEN_SOURCE 700

#include <libavcodec/avcodec.h>
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
#include <openssl/evp.h>

#include <ctype.h>
#include <inttypes.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_THUMB_W 96
#define MAX_THUMB_H 128

static void logging(const char *fmt, ...);
static int is_video_file(const AVFormatContext *fmt_ctx,
                         const AVStream *stream);
static int decode_packet(AVPacket *pPacket, AVCodecContext *pCodecContext,
                         AVFrame *pFrame, const char *out_filename,
                         int add_border);
static int apply_filmstrip_filter(AVFrame *src_frame, AVFrame **dst_frame);
static int save_png_frame(AVFrame *pFrame, const char *filename,
                          int add_border);
static char *path_to_uri(const char *input);
static void compute_md5_hex(const char *str, char out_hex[33]);

int main(int argc, const char *argv[]) {
  if (argc < 2) {
    printf("You need to specify a media file.\n");
    return -1;
  }

  char *uri = path_to_uri(argv[1]);
  if (!uri) {
    logging("failed to build URI for %s", argv[1]);
    return -1;
  }

  char md5_hex[33];
  compute_md5_hex(uri, md5_hex);
  free(uri);

  char out_filename[40];
  snprintf(out_filename, sizeof(out_filename), "%s.png", md5_hex);

  logging("initializing all the containers, codecs and protocols.");

  AVFormatContext *pFormatContext = avformat_alloc_context();
  if (!pFormatContext) {
    logging("ERROR could not allocate memory for Format Context");
    return -1;
  }

  logging("opening the input file (%s) and loading format (container) header",
          argv[1]);
  if (avformat_open_input(&pFormatContext, argv[1], NULL, NULL) != 0) {
    logging("ERROR could not open the file");
    avformat_free_context(pFormatContext);
    return -1;
  }

  logging("format %s, duration %lld us, bit_rate %lld",
          pFormatContext->iformat->name, (long long)pFormatContext->duration,
          (long long)pFormatContext->bit_rate);

  logging("finding stream info from format");
  if (avformat_find_stream_info(pFormatContext, NULL) < 0) {
    logging("ERROR could not get the stream info");
    avformat_close_input(&pFormatContext);
    return -1;
  }

  const AVCodec *pCodec = NULL;
  AVCodecParameters *pCodecParameters = NULL;
  int video_stream_index = -1;

  for (unsigned int i = 0; i < pFormatContext->nb_streams; i++) {
    AVCodecParameters *pLocalCodecParameters =
        pFormatContext->streams[i]->codecpar;
    logging("AVStream->time_base before open coded %d/%d",
            pFormatContext->streams[i]->time_base.num,
            pFormatContext->streams[i]->time_base.den);
    logging("AVStream->r_frame_rate before open coded %d/%d",
            pFormatContext->streams[i]->r_frame_rate.num,
            pFormatContext->streams[i]->r_frame_rate.den);
    logging("AVStream->start_time %" PRId64,
            pFormatContext->streams[i]->start_time);
    logging("AVStream->duration %" PRId64,
            pFormatContext->streams[i]->duration);

    logging("finding the proper decoder (CODEC)");

    const AVCodec *pLocalCodec =
        avcodec_find_decoder(pLocalCodecParameters->codec_id);
    if (pLocalCodec == NULL) {
      logging("ERROR unsupported codec!");
      continue;
    }

    if (pLocalCodecParameters->codec_type == AVMEDIA_TYPE_VIDEO) {
      if (video_stream_index == -1) {
        video_stream_index = (int)i;
        pCodec = pLocalCodec;
        pCodecParameters = pLocalCodecParameters;
      }

      logging("Video Codec: resolution %d x %d", pLocalCodecParameters->width,
              pLocalCodecParameters->height);
    } else if (pLocalCodecParameters->codec_type == AVMEDIA_TYPE_AUDIO) {
      logging("Audio Codec: %d channels, sample rate %d",
              pLocalCodecParameters->ch_layout.nb_channels,
              pLocalCodecParameters->sample_rate);
    }

    logging("\tCodec %s ID %d bit_rate %lld", pLocalCodec->name,
            pLocalCodec->id, (long long)pLocalCodecParameters->bit_rate);
  }

  if (video_stream_index == -1) {
    logging("File %s does not contain a video stream!", argv[1]);
    avformat_close_input(&pFormatContext);
    return -1;
  }

  AVCodecContext *pCodecContext = avcodec_alloc_context3(pCodec);
  if (!pCodecContext) {
    logging("failed to allocated memory for AVCodecContext");
    avformat_close_input(&pFormatContext);
    return -1;
  }

  if (avcodec_parameters_to_context(pCodecContext, pCodecParameters) < 0) {
    logging("failed to copy codec params to codec context");
    avcodec_free_context(&pCodecContext);
    avformat_close_input(&pFormatContext);
    return -1;
  }

  if (avcodec_open2(pCodecContext, pCodec, NULL) < 0) {
    logging("failed to open codec through avcodec_open2");
    avcodec_free_context(&pCodecContext);
    avformat_close_input(&pFormatContext);
    return -1;
  }

  AVFrame *pFrame = av_frame_alloc();
  if (!pFrame) {
    logging("failed to allocate memory for AVFrame");
    avcodec_free_context(&pCodecContext);
    avformat_close_input(&pFormatContext);
    return -1;
  }

  AVPacket *pPacket = av_packet_alloc();
  if (!pPacket) {
    logging("failed to allocate memory for AVPacket");
    av_frame_free(&pFrame);
    avcodec_free_context(&pCodecContext);
    avformat_close_input(&pFormatContext);
    return -1;
  }

  int add_border = is_video_file(
      pFormatContext, pFormatContext->streams[video_stream_index]);
  logging("detected input type: %s", add_border ? "video" : "picture");

  int response = 0;
  int saved = 0;

  while (av_read_frame(pFormatContext, pPacket) >= 0) {
    if (pPacket->stream_index == video_stream_index) {
      logging("AVPacket->pts %" PRId64, pPacket->pts);
      response = decode_packet(pPacket, pCodecContext, pFrame, out_filename,
                               add_border);
      if (response < 0) {
        av_packet_unref(pPacket);
        break;
      }
      if (response > 0) {
        saved = 1;
        av_packet_unref(pPacket);
        break;
      }
    }
    av_packet_unref(pPacket);
  }

  logging("releasing all the resources");

  avformat_close_input(&pFormatContext);
  av_packet_free(&pPacket);
  av_frame_free(&pFrame);
  avcodec_free_context(&pCodecContext);
  return saved ? 0 : -1;
}

static void logging(const char *fmt, ...) {
  va_list args;
  fprintf(stderr, "LOG: ");
  va_start(args, fmt);
  vfprintf(stderr, fmt, args);
  va_end(args);
  fprintf(stderr, "\n");
}

static int is_video_file(const AVFormatContext *fmt_ctx,
                         const AVStream *stream) {
  if (stream->disposition & AV_DISPOSITION_ATTACHED_PIC) {
    return 0;
  }
  const char *name = fmt_ctx->iformat ? fmt_ctx->iformat->name : "";
  if (strcmp(name, "image2") == 0 || strcmp(name, "image2pipe") == 0 ||
      strcmp(name, "ico") == 0 || strcmp(name, "gif") == 0 ||
      strstr(name, "_pipe") != NULL) {
    return 0;
  }
  return 1;
}

/* Returns >0 when a PNG frame was saved, 0 to continue, <0 on error. */
static int decode_packet(AVPacket *pPacket, AVCodecContext *pCodecContext,
                         AVFrame *pFrame, const char *out_filename,
                         int add_border) {
  int response = avcodec_send_packet(pCodecContext, pPacket);
  if (response < 0) {
    logging("Error while sending a packet to the decoder: %s",
            av_err2str(response));
    return response;
  }

  while (response >= 0) {
    response = avcodec_receive_frame(pCodecContext, pFrame);
    if (response == AVERROR(EAGAIN) || response == AVERROR_EOF) {
      break;
    } else if (response < 0) {
      logging("Error while receiving a frame from the decoder: %s",
              av_err2str(response));
      return response;
    }

    if (response >= 0) {
      logging("Frame %lld (type=%c, size=%d bytes, format=%d) pts %lld key_frame %d",
              (long long)pCodecContext->frame_num,
              av_get_picture_type_char(pFrame->pict_type), pPacket->size,
              pFrame->format, (long long)pFrame->pts,
              (pFrame->flags & AV_FRAME_FLAG_KEY) ? 1 : 0);

      if (save_png_frame(pFrame, out_filename, add_border) < 0) {
        return -1;
      }
      logging("Saved thumbnail to %s", out_filename);
      return 1;
    }
  }
  return 0;
}

static int apply_filmstrip_filter(AVFrame *src_frame, AVFrame **dst_frame) {
  const int bar_w = 10;
  const int hole_w = 4;
  const int hole_h = 3;
  const int gap = 4;
  const int x_left = (bar_w - hole_w) / 2;
  const int x_right = src_frame->width + bar_w + x_left;

  int n_holes = (src_frame->height - gap) / (hole_h + gap);
  if (n_holes < 1) {
    n_holes = 1;
  }
  int total_holes_h = n_holes * hole_h + (n_holes - 1) * gap;
  int start_y = (src_frame->height - total_holes_h) / 2;
  if (start_y < 0) {
    start_y = 0;
  }

  /* 64 bytes per drawbox clause * 2 sides * n_holes + pad prefix. */
  size_t desc_cap = 128 + (size_t)n_holes * 160;
  char *filter_descr = malloc(desc_cap);
  if (!filter_descr) {
    return -1;
  }

  int written = snprintf(filter_descr, desc_cap, "pad=iw+%d:ih:%d:0:black",
                         bar_w * 2, bar_w);
  size_t pos = written > 0 ? (size_t)written : 0;

  for (int i = 0; i < n_holes && pos < desc_cap; i++) {
    int y = start_y + i * (hole_h + gap);
    int n = snprintf(
        filter_descr + pos, desc_cap - pos,
        ",drawbox=x=%d:y=%d:w=%d:h=%d:color=white:t=fill"
        ",drawbox=x=%d:y=%d:w=%d:h=%d:color=white:t=fill",
        x_left, y, hole_w, hole_h, x_right, y, hole_w, hole_h);
    if (n < 0) {
      free(filter_descr);
      return -1;
    }
    pos += (size_t)n;
  }

  AVFilterGraph *graph = avfilter_graph_alloc();
  AVFilterInOut *outputs = avfilter_inout_alloc();
  AVFilterInOut *inputs = avfilter_inout_alloc();
  AVFrame *out_frame = av_frame_alloc();
  AVFilterContext *buffersrc_ctx = NULL;
  AVFilterContext *buffersink_ctx = NULL;
  int ret = -1;

  if (!graph || !outputs || !inputs || !out_frame) {
    goto cleanup;
  }

  const AVFilter *buffersrc = avfilter_get_by_name("buffer");
  const AVFilter *buffersink = avfilter_get_by_name("buffersink");
  char args[256];
  snprintf(args, sizeof(args),
           "video_size=%dx%d:pix_fmt=%d:time_base=1/25:pixel_aspect=1/1",
           src_frame->width, src_frame->height, src_frame->format);

  ret = avfilter_graph_create_filter(&buffersrc_ctx, buffersrc, "in", args,
                                     NULL, graph);
  if (ret < 0) {
    logging("ERROR cannot create buffer source: %s", av_err2str(ret));
    goto cleanup;
  }

  ret = avfilter_graph_create_filter(&buffersink_ctx, buffersink, "out", NULL,
                                     NULL, graph);
  if (ret < 0) {
    logging("ERROR cannot create buffer sink: %s", av_err2str(ret));
    goto cleanup;
  }

  outputs->name = av_strdup("in");
  outputs->filter_ctx = buffersrc_ctx;
  outputs->pad_idx = 0;
  outputs->next = NULL;

  inputs->name = av_strdup("out");
  inputs->filter_ctx = buffersink_ctx;
  inputs->pad_idx = 0;
  inputs->next = NULL;

  ret = avfilter_graph_parse_ptr(graph, filter_descr, &inputs, &outputs, NULL);
  if (ret < 0) {
    logging("ERROR cannot parse filter graph: %s", av_err2str(ret));
    goto cleanup;
  }

  ret = avfilter_graph_config(graph, NULL);
  if (ret < 0) {
    logging("ERROR cannot configure filter graph: %s", av_err2str(ret));
    goto cleanup;
  }

  ret = av_buffersrc_add_frame_flags(buffersrc_ctx, src_frame,
                                     AV_BUFFERSRC_FLAG_KEEP_REF);
  if (ret < 0) {
    logging("ERROR cannot feed filter graph: %s", av_err2str(ret));
    goto cleanup;
  }

  ret = av_buffersink_get_frame(buffersink_ctx, out_frame);
  if (ret < 0) {
    logging("ERROR cannot pull filtered frame: %s", av_err2str(ret));
    goto cleanup;
  }

  *dst_frame = out_frame;
  out_frame = NULL;
  ret = 0;

cleanup:
  free(filter_descr);
  av_frame_free(&out_frame);
  avfilter_inout_free(&inputs);
  avfilter_inout_free(&outputs);
  avfilter_graph_free(&graph);
  return ret;
}

static int save_png_frame(AVFrame *pFrame, const char *filename,
                          int add_border) {
  int src_w = pFrame->width;
  int src_h = pFrame->height;
  if (src_w <= 0 || src_h <= 0) {
    logging("Invalid frame dimensions: %dx%d", src_w, src_h);
    return -1;
  }

  double scale_w = (double)MAX_THUMB_W / src_w;
  double scale_h = (double)MAX_THUMB_H / src_h;
  double scale = scale_w < scale_h ? scale_w : scale_h;
  if (scale > 1.0) {
    scale = 1.0;
  }

  int dst_w = (int)(src_w * scale + 0.5);
  int dst_h = (int)(src_h * scale + 0.5);
  if (dst_w < 1) {
    dst_w = 1;
  }
  if (dst_h < 1) {
    dst_h = 1;
  }

  struct SwsContext *sws_ctx = sws_getContext(
      src_w, src_h, (enum AVPixelFormat)pFrame->format, dst_w, dst_h,
      AV_PIX_FMT_RGB24, SWS_BILINEAR, NULL, NULL, NULL);
  if (!sws_ctx) {
    logging("ERROR could not initialize sws context");
    return -1;
  }

  AVFrame *rgb_frame = av_frame_alloc();
  if (!rgb_frame) {
    sws_freeContext(sws_ctx);
    return -1;
  }

  rgb_frame->format = AV_PIX_FMT_RGB24;
  rgb_frame->width = dst_w;
  rgb_frame->height = dst_h;
  if (av_frame_get_buffer(rgb_frame, 1) < 0) {
    logging("ERROR could not allocate RGB frame buffer");
    av_frame_free(&rgb_frame);
    sws_freeContext(sws_ctx);
    return -1;
  }

  sws_scale(sws_ctx, (const uint8_t *const *)pFrame->data, pFrame->linesize, 0,
            src_h, rgb_frame->data, rgb_frame->linesize);
  sws_freeContext(sws_ctx);

  AVFrame *filtered_frame = NULL;
  AVFrame *encode_frame = rgb_frame;
  if (add_border) {
    if (apply_filmstrip_filter(rgb_frame, &filtered_frame) < 0) {
      logging("ERROR could not apply filmstrip border filter");
      av_frame_free(&rgb_frame);
      return -1;
    }
    encode_frame = filtered_frame;
  }

  const AVCodec *png_codec = avcodec_find_encoder(AV_CODEC_ID_PNG);
  if (!png_codec) {
    logging("ERROR PNG encoder not found");
    av_frame_free(&filtered_frame);
    av_frame_free(&rgb_frame);
    return -1;
  }

  AVCodecContext *enc_ctx = avcodec_alloc_context3(png_codec);
  if (!enc_ctx) {
    av_frame_free(&filtered_frame);
    av_frame_free(&rgb_frame);
    return -1;
  }

  enc_ctx->width = encode_frame->width;
  enc_ctx->height = encode_frame->height;
  enc_ctx->pix_fmt = AV_PIX_FMT_RGB24;
  enc_ctx->time_base = (AVRational){1, 25};

  if (avcodec_open2(enc_ctx, png_codec, NULL) < 0) {
    logging("ERROR could not open PNG encoder");
    avcodec_free_context(&enc_ctx);
    av_frame_free(&filtered_frame);
    av_frame_free(&rgb_frame);
    return -1;
  }

  AVPacket *pkt = av_packet_alloc();
  if (!pkt) {
    avcodec_free_context(&enc_ctx);
    av_frame_free(&filtered_frame);
    av_frame_free(&rgb_frame);
    return -1;
  }

  int ret = avcodec_send_frame(enc_ctx, encode_frame);
  if (ret >= 0) {
    ret = avcodec_receive_packet(enc_ctx, pkt);
  }

  if (ret >= 0) {
    FILE *f = fopen(filename, "wb");
    if (!f) {
      logging("ERROR could not open %s for writing", filename);
      ret = -1;
    } else {
      if (fwrite(pkt->data, 1, (size_t)pkt->size, f) != (size_t)pkt->size) {
        logging("ERROR failed to write PNG data");
        ret = -1;
      }
      fclose(f);
    }
  } else {
    logging("ERROR failed to encode PNG: %s", av_err2str(ret));
  }

  av_packet_free(&pkt);
  avcodec_free_context(&enc_ctx);
  av_frame_free(&filtered_frame);
  av_frame_free(&rgb_frame);
  return ret < 0 ? -1 : 0;
}

static int is_unreserved_or_slash(unsigned char c) {
  return isalnum(c) || c == '-' || c == '.' || c == '_' || c == '~' || c == '/';
}

/* Strip trailing newlines, resolve to absolute path if local, return file:// URI. */
static char *path_to_uri(const char *input) {
  size_t len = strlen(input);
  while (len > 0 && (input[len - 1] == '\n' || input[len - 1] == '\r')) {
    len--;
  }

  char *trimmed = malloc(len + 1);
  if (!trimmed) {
    return NULL;
  }
  memcpy(trimmed, input, len);
  trimmed[len] = '\0';

  /* Already a URI scheme (e.g. file://, http://, https://) */
  if (strstr(trimmed, "://") != NULL) {
    return trimmed;
  }

  char resolved[PATH_MAX];
  const char *abs_path = realpath(trimmed, resolved);
  if (!abs_path) {
    abs_path = trimmed;
  }

  const char *prefix = "file://";
  size_t prefix_len = strlen(prefix);
  size_t path_len = strlen(abs_path);

  char *uri = malloc(prefix_len + path_len * 3 + 1);
  if (!uri) {
    free(trimmed);
    return NULL;
  }

  memcpy(uri, prefix, prefix_len);
  size_t pos = prefix_len;

  for (size_t i = 0; i < path_len; i++) {
    unsigned char c = (unsigned char)abs_path[i];
    if (is_unreserved_or_slash(c)) {
      uri[pos++] = (char)c;
    } else {
      static const char hex[] = "0123456789ABCDEF";
      uri[pos++] = '%';
      uri[pos++] = hex[c >> 4];
      uri[pos++] = hex[c & 0x0F];
    }
  }
  uri[pos] = '\0';

  free(trimmed);
  return uri;
}

static void compute_md5_hex(const char *str, char out_hex[33]) {
  unsigned char digest[EVP_MAX_MD_SIZE];
  unsigned int digest_len = 0;

  EVP_Digest(str, strlen(str), digest, &digest_len, EVP_md5(), NULL);

  for (unsigned int i = 0; i < digest_len && i < 16; i++) {
    snprintf(out_hex + i * 2, 3, "%02x", digest[i]);
  }
  out_hex[32] = '\0';
}
