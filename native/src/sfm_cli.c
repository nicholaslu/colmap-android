/* sfm_cli: command-line front end of libcolmap_android.so (same code path as the app).
 *
 *   sfm_cli key=value [key=value ...]
 *   sfm_cli @options.txt            (one key=value per line)
 *
 * Keys are those of sfm_api.h. SIGINT/SIGTERM cancel the job cleanly.
 */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sfm_api.h"

static sfm_job* g_job;

static void on_signal(int sig) {
  (void)sig;
  if (g_job) sfm_cancel(g_job);
}

static void on_progress(void* user, int stage, double fraction, const char* msg) {
  static const char* names[] = {"setup", "features", "matching", "mapping", "output"};
  static int last_stage = -1;
  static int last_pct = -1;
  int pct = (int)(fraction * 100.0);
  (void)user;
  if (stage == last_stage && pct / 5 == last_pct / 5) return;
  last_stage = stage;
  last_pct = pct;
  fprintf(stderr, "[%-8s] %3d%%  %s\n", stage >= 0 && stage <= 4 ? names[stage] : "?", pct, msg);
}

int main(int argc, char** argv) {
  size_t cap = 4096, len = 0;
  char* opts = (char*)malloc(cap);
  int i, rc;
  if (argc < 2) {
    fprintf(stderr, "usage: %s key=value ... | @options.txt\n%s\n", argv[0], sfm_version());
    return 2;
  }
  opts[0] = 0;
  for (i = 1; i < argc; ++i) {
    const char* text = argv[i];
    char* file_buf = NULL;
    size_t n;
    if (text[0] == '@') {
      FILE* f = fopen(text + 1, "rb");
      long sz;
      if (!f) { fprintf(stderr, "cannot open %s\n", text + 1); return 2; }
      fseek(f, 0, SEEK_END); sz = ftell(f); fseek(f, 0, SEEK_SET);
      file_buf = (char*)malloc((size_t)sz + 1);
      sz = (long)fread(file_buf, 1, (size_t)sz, f);
      file_buf[sz] = 0;
      fclose(f);
      text = file_buf;
    }
    n = strlen(text);
    while (len + n + 2 > cap) { cap *= 2; opts = (char*)realloc(opts, cap); }
    memcpy(opts + len, text, n);
    len += n;
    opts[len++] = '\n';
    opts[len] = 0;
    free(file_buf);
  }
  fprintf(stderr, "%s\n", sfm_version());
  g_job = sfm_create();
  if (!g_job) { fprintf(stderr, "sfm_create failed\n"); return 5; }
  signal(SIGINT, on_signal);
  signal(SIGTERM, on_signal);
  rc = sfm_run(g_job, opts, on_progress, NULL);
  printf("%s\n", sfm_report_json(g_job));
  if (rc != SFM_OK) fprintf(stderr, "error %d: %s\n", rc, sfm_last_error(g_job));
  sfm_destroy(g_job);
  free(opts);
  return rc;
}
