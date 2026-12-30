/* Copyright (c) 2026 Xiph.Org Foundation and contributors */
/*
   Redistribution and use in source and binary forms, with or without
   modification, are permitted provided that the following conditions
   are met:

   - Redistributions of source code must retain the above copyright
   notice, this list of conditions and the following disclaimer.

   - Redistributions in binary form must reproduce the above copyright
   notice, this list of conditions and the following disclaimer in the
   documentation and/or other materials provided with the distribution.

   THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
   ``AS IS'' AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
   LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
   A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER
   OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
   EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
   PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
   PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF
   LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
   NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
   SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
*/

/* When a lost packet hides a switch between CELT and SILK, the decoder blends
   in 5 ms of concealed audio. OPUS_SET_GAIN used to be applied to that audio
   twice: once on its own and once more with the rest of the frame. */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "opus.h"
#include "../src/opus_private.h"
#include "test_opus_common.h"

#ifndef TEST_DATA_DIR
#define TEST_DATA_DIR "tests/data"
#endif

#define FS 48000
#define CHANNELS 1
#define FRAME_SIZE 960
#define MAX_SAMPLES FS
#define MAX_PACKET 1500

static opus_int16 pcm[MAX_SAMPLES*CHANNELS];

int main(int argc, char **argv)
{
   static const int gains[] = {-6*256, 0, 6*256}; /* dB in Q8 */
   int samples;
   int i, k, lossy;

   (void)Rz; (void)Rw;
   iseed = 0;
   /* Read the 16-bit PCM WAV input. */
   {
      unsigned char h[8];
      FILE *f = fopen(argc > 1 ? argv[1] : TEST_DATA_DIR "/decoder_gain.wav", "rb");
      expect_true(f != NULL, "cannot open the input WAV file");
      expect_true(fseek(f, 12, SEEK_SET) == 0, "invalid WAV file");
      for (;;)
      {
         opus_int32 size;
         expect_true(fread(h, 1, 8, f) == 8, "no data chunk in the WAV file");
         size = h[4] | h[5]<<8 | h[6]<<16;
         if (memcmp(h, "data", 4) == 0)
         {
            samples = size/(2*CHANNELS);
            expect_true(samples <= MAX_SAMPLES, "WAV file too long");
            break;
         }
         expect_true(fseek(f, size, SEEK_CUR) == 0, "invalid WAV file");
      }
      for (i=0;i<samples*CHANNELS;i++)
      {
         expect_true(fread(h, 1, 2, f) == 2, "truncated WAV file");
         pcm[i] = (opus_int16)(h[0] | h[1]<<8);
      }
      fclose(f);
   }

   for (k=0;k<3;k++) for (lossy=0;lossy<2;lossy++)
   {
      unsigned char packet[MAX_PACKET];
      opus_int16 ref[FRAME_SIZE], out[FRAME_SIZE];
      double gain = pow(10., gains[k]/(20.*256));
      double worst = 0;
      int prev_celt = -1;
      int switches = 0, blended = 0;
      int err, frame;
      int lost = 0;
      OpusEncoder *enc;
      OpusDecoder *dec, *ref_dec;

      fprintf(stderr, "  Gain of %d dB, %s... ", gains[k]/256,
            lossy ? "mode switches lost" : "no loss");
      enc = opus_encoder_create(FS, CHANNELS, OPUS_APPLICATION_AUDIO, &err);
      opus_test_assert(err == OPUS_OK && enc != NULL);
      dec = opus_decoder_create(FS, CHANNELS, &err);
      opus_test_assert(err == OPUS_OK && dec != NULL);
      ref_dec = opus_decoder_create(FS, CHANNELS, &err);
      opus_test_assert(err == OPUS_OK && ref_dec != NULL);
      opus_test_assert(opus_encoder_ctl(enc, OPUS_SET_BITRATE(32000)) == OPUS_OK);
      opus_test_assert(opus_decoder_ctl(dec, OPUS_SET_GAIN(gains[k])) == OPUS_OK);

      for (frame=0;(frame+1)*FRAME_SIZE<=samples;frame++)
      {
         int len, celt;
         int was_lost = lost;
         opus_uint32 enc_range, dec_range;

         /* Encoder: SILK for 10 frames, CELT for 10 frames, then SILK again. The
            SILK->CELT switch shows up in the ToC one frame after it is requested. */
         opus_test_assert(opus_encoder_ctl(enc, OPUS_SET_FORCE_MODE(
               (frame/10)&1 ? MODE_CELT_ONLY : MODE_SILK_ONLY)) == OPUS_OK);
         len = opus_encode(enc, pcm+frame*FRAME_SIZE, FRAME_SIZE, packet, MAX_PACKET);
         opus_test_assert(len > 0);
         opus_test_assert(opus_encoder_ctl(enc, OPUS_GET_FINAL_RANGE(&enc_range)) == OPUS_OK);
         celt = packet[0]>>7;

         /* Decoder: losing the packet that carries the switch forces a blend. */
         lost = lossy && frame > 0 && frame%10 == 0;
         if (lost)
         {
            opus_test_assert(opus_decode(ref_dec, NULL, 0, ref, FRAME_SIZE, 0) == FRAME_SIZE);
            opus_test_assert(opus_decode(dec, NULL, 0, out, FRAME_SIZE, 0) == FRAME_SIZE);
         } else {
            opus_test_assert(opus_decode(ref_dec, packet, len, ref, FRAME_SIZE, 0) == FRAME_SIZE);
            opus_test_assert(opus_decode(dec, packet, len, out, FRAME_SIZE, 0) == FRAME_SIZE);
            opus_test_assert(opus_decoder_ctl(dec, OPUS_GET_FINAL_RANGE(&dec_range)) == OPUS_OK);
            expect_true(enc_range == dec_range, "encoder and decoder are out of sync");
            if (prev_celt >= 0 && celt != prev_celt)
            {
               switches++;
               blended += was_lost;
            }
            prev_celt = celt;
         }

         /* The gain must be the only difference between the two outputs. */
         for (i=0;i<FRAME_SIZE;i++)
         {
            double diff = fabs(out[i] - gain*ref[i]);
            if (diff > worst) worst = diff;
            if (diff > 4 + .01*fabs(gain*ref[i]))
            {
               fprintf(stderr, "frame %d, sample %d: got %d, expected %.0f\n",
                     frame, i, out[i], gain*ref[i]);
               test_failed();
            }
         }
      }
      expect_true(switches == 2, "encoder did not switch modes as requested");
      expect_true(blended == 2*lossy, "the lossy transitions were not exercised");
      fprintf(stderr, "largest error %.1f, OK\n", worst);
      opus_encoder_destroy(enc);
      opus_decoder_destroy(dec);
      opus_decoder_destroy(ref_dec);
   }
   fprintf(stderr, "All decoder gain tests passed.\n");
   return 0;
}
