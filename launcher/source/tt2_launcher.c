/* tt2_launcher.c -- 64-bit launcher hooks for Mini Titanes 2.
 *
 * Overrides weak hooks declared in runtime/launcher/source/launcher.h:
 *   - verifies that an .obb expansion file exists in obb/ (regardless of name);
 *   - displays clear Spanish (ASCII-safe) setup and error prompts using game.apk
 *     and obb/obb.obb as examples while accepting any filename.
 * MIT.
 */
#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "launcher.h"
#include "rt_settings.h"

#define GAME_DIR "sdmc:" PORT_ROOT_PATH

int port_launcher_check(char *status, size_t scap, char *help, size_t hcap) {
  char dir[384];
  snprintf(dir, sizeof dir, "%s/obb", GAME_DIR);
  DIR *d = opendir(dir);
  char best[256] = "";
  off_t best_size = -1;
  if (d) {
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
      const char *nm = e->d_name;
      size_t nl = strlen(nm);
      if (nm[0] == '.' || nl < 5 || strcasecmp(nm + nl - 4, ".obb") != 0)
        continue;
      char full[700];
      snprintf(full, sizeof full, "%s/%s", dir, nm);
      struct stat st;
      if (stat(full, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0)
        continue;
      if (!strncasecmp(nm, "patch.", 6))
        continue;
      if (!best[0] || st.st_size > best_size) {
        best_size = st.st_size;
        snprintf(best, sizeof best, "%.255s", nm);
      }
    }
    closedir(d);
  }
  if (best[0]) {
    if (status && scap)
      snprintf(status, scap, "OBB: %s", best);
    if (help && hcap)
      help[0] = 0;
    return 0;
  }
  if (status && scap)
    snprintf(status, scap, "OBB: NO ENCONTRADO");
  if (help && hcap)
    snprintf(help, hcap,
             "Copia el archivo .obb de Mini Titanes 2 (cualquier nombre, ej. obb.obb) en:\n"
             "  %s/obb/\n",
             GAME_DIR);
  return -1;
}

void port_launcher_apk_help(void) {
  printf("\nCopia el archivo .apk de Mini Titanes 2 (v1.1.10, cualquier nombre,\n"
         "ej. game.apk) en:\n  %s/\n",
         GAME_DIR);
}

void port_launcher_instructions(void) {
  printf("  1. copia el .apk (ej. game.apk) en " PORT_ROOT_PATH "/\n"
         "     y el .obb (ej. obb.obb) en " PORT_ROOT_PATH "/obb/\n"
         "     (no importa el nombre de los archivos mientras sean de Mini Titanes 2)\n"
         "  2. abrelo desde un forwarder (.nsp) instalado en el menu HOME\n");
}
