#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "projection.h"

#include "core/uuid.h"
#include "file/fs.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <io.h>
#include <sys/stat.h>
#define databind_compiler_fdopen _fdopen
#define databind_compiler_open _open
#define DATABIND_COMPILER_TEMP_OPEN_FLAGS (_O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY)
#define DATABIND_COMPILER_TEMP_OPEN_MODE (_S_IREAD | _S_IWRITE)
#else
#include <sys/stat.h>
#include <unistd.h>
#define databind_compiler_fdopen fdopen
#define databind_compiler_open open
#define DATABIND_COMPILER_TEMP_OPEN_FLAGS (O_WRONLY | O_CREAT | O_EXCL)
#define DATABIND_COMPILER_TEMP_OPEN_MODE 0666
#endif

#define DATABIND_COMPILER_TEMP_OUTPUT_ATTEMPTS 16u

typedef struct artifact_name_row {
  databind_compiler_artifact_kind kind;
  const char *name;
} artifact_name_row;

typedef struct transport_name_row {
  databind_compiler_transport_kind kind;
  const char *name;
} transport_name_row;

static const artifact_name_row ARTIFACT_NAMES[] = {
    {DATABIND_COMPILER_ARTIFACT_NATIVE, "native"},
    {DATABIND_COMPILER_ARTIFACT_PLUGIN, "plugin"},
    {DATABIND_COMPILER_ARTIFACT_WASM, "wasm"},
    {DATABIND_COMPILER_ARTIFACT_OPENAPI, "openapi"},
    {DATABIND_COMPILER_ARTIFACT_MOCK, "mock"},
};

static const transport_name_row TRANSPORT_NAMES[] = {
    {DATABIND_COMPILER_TRANSPORT_HTTP, "http"},
    {DATABIND_COMPILER_TRANSPORT_RPC, "rpc"},
    {DATABIND_COMPILER_TRANSPORT_SOCKET, "socket"},
    {DATABIND_COMPILER_TRANSPORT_FLOWMQ, "flowmq"},
    {DATABIND_COMPILER_TRANSPORT_MQTT, "mqtt"},
    {DATABIND_COMPILER_TRANSPORT_WEBSOCKET, "websocket"},
};

static int artifact_kind_known(databind_compiler_artifact_kind kind) {
  size_t i;
  for (i = 0u; i < sizeof(ARTIFACT_NAMES) / sizeof(ARTIFACT_NAMES[0]); ++i)
    if (ARTIFACT_NAMES[i].kind == kind) return 1;
  return 0;
}

static int transport_kind_known(databind_compiler_transport_kind kind) {
  size_t i;
  for (i = 0u; i < sizeof(TRANSPORT_NAMES) / sizeof(TRANSPORT_NAMES[0]); ++i)
    if (TRANSPORT_NAMES[i].kind == kind) return 1;
  return 0;
}

const char *databind_compiler_artifact_name(
    databind_compiler_artifact_kind kind) {
  size_t i;
  for (i = 0u; i < sizeof(ARTIFACT_NAMES) / sizeof(ARTIFACT_NAMES[0]); ++i)
    if (ARTIFACT_NAMES[i].kind == kind) return ARTIFACT_NAMES[i].name;
  return NULL;
}

int databind_compiler_artifact_parse(
    const char *name,
    databind_compiler_artifact_kind *out_kind) {
  size_t i;
  if (name == NULL || name[0] == '\0' || out_kind == NULL) return -1;
  for (i = 0u; i < sizeof(ARTIFACT_NAMES) / sizeof(ARTIFACT_NAMES[0]); ++i) {
    if (strcmp(name, ARTIFACT_NAMES[i].name) == 0) {
      *out_kind = ARTIFACT_NAMES[i].kind;
      return 0;
    }
  }
  return -1;
}

const char *databind_compiler_transport_name(
    databind_compiler_transport_kind kind) {
  size_t i;
  for (i = 0u; i < sizeof(TRANSPORT_NAMES) / sizeof(TRANSPORT_NAMES[0]); ++i)
    if (TRANSPORT_NAMES[i].kind == kind) return TRANSPORT_NAMES[i].name;
  return NULL;
}

int databind_compiler_transport_parse(
    const char *name,
    databind_compiler_transport_kind *out_kind) {
  size_t i;
  if (name == NULL || name[0] == '\0' || out_kind == NULL) return -1;
  for (i = 0u; i < sizeof(TRANSPORT_NAMES) / sizeof(TRANSPORT_NAMES[0]); ++i) {
    if (strcmp(name, TRANSPORT_NAMES[i].name) == 0) {
      *out_kind = TRANSPORT_NAMES[i].kind;
      return 0;
    }
  }
  return -1;
}

const char *databind_compiler_projection_id_name(
    databind_compiler_projection_id id) {
  if (id.axis == DATABIND_COMPILER_PROJECTION_AXIS_ARTIFACT)
    return databind_compiler_artifact_name(
        (databind_compiler_artifact_kind)id.kind);
  if (id.axis == DATABIND_COMPILER_PROJECTION_AXIS_TRANSPORT)
    return databind_compiler_transport_name(
        (databind_compiler_transport_kind)id.kind);
  return NULL;
}

int databind_compiler_projection_id_equal(
    databind_compiler_projection_id left,
    databind_compiler_projection_id right) {
  return left.axis == right.axis && left.kind == right.kind;
}

static int projection_id_known(databind_compiler_projection_id id) {
  if (id.axis == DATABIND_COMPILER_PROJECTION_AXIS_ARTIFACT)
    return artifact_kind_known((databind_compiler_artifact_kind)id.kind);
  if (id.axis == DATABIND_COMPILER_PROJECTION_AXIS_TRANSPORT)
    return transport_kind_known((databind_compiler_transport_kind)id.kind);
  return 0;
}

int databind_compiler_projection_requests_valid(
    const databind_compiler_projection_request *requests,
    size_t request_count) {
  size_t i;
  size_t j;

  if (request_count != 0u && requests == NULL) return 0;

  for (i = 0u; i < request_count; ++i) {
    if (!projection_id_known(requests[i].id)) return 0;
    for (j = 0u; j < i; ++j)
      if (databind_compiler_projection_id_equal(
              requests[i].id, requests[j].id))
        return 0;
  }
  return 1;
}

static int backends_valid(
    const databind_compiler_projection_backend *backends,
    size_t backend_count) {
  size_t i;
  size_t j;

  if (backend_count != 0u && backends == NULL) return 0;

  for (i = 0u; i < backend_count; ++i) {
    const char *canonical_name;
    if (!projection_id_known(backends[i].id) ||
        backends[i].name == NULL ||
        backends[i].name[0] == '\0' ||
        backends[i].generate == NULL ||
        (backends[i].output_policy != DATABIND_COMPILER_OUTPUT_SELF_PUBLISHED &&
         backends[i].output_policy != DATABIND_COMPILER_OUTPUT_STAGED_SINGLE &&
         backends[i].output_policy != DATABIND_COMPILER_OUTPUT_STAGED_MULTI))
      return 0;

    canonical_name = databind_compiler_projection_id_name(backends[i].id);
    if (canonical_name == NULL ||
        strcmp(backends[i].name, canonical_name) != 0)
      return 0;

    for (j = 0u; j < i; ++j)
      if (databind_compiler_projection_id_equal(
              backends[i].id, backends[j].id))
        return 0;
  }
  return 1;
}

static const databind_compiler_projection_backend *find_backend(
    const databind_compiler_projection_backend *backends,
    size_t backend_count,
    databind_compiler_projection_id id) {
  size_t i;
  for (i = 0u; i < backend_count; ++i)
    if (databind_compiler_projection_id_equal(backends[i].id, id))
      return &backends[i];
  return NULL;
}

int databind_compiler_projection_selection_valid(
    const databind_compiler_projection_request *requests,
    size_t request_count,
    const databind_compiler_projection_backend *backends,
    size_t backend_count) {
  size_t i;
  if (!databind_compiler_projection_requests_valid(
          requests, request_count) ||
      !backends_valid(backends, backend_count))
    return 0;

  for (i = 0u; i < request_count; ++i)
    if (find_backend(backends, backend_count, requests[i].id) == NULL)
      return 0;
  return 1;
}

int databind_compiler_projection_all_staged_single(
    const databind_compiler_projection_request *requests,
    size_t request_count,
    const databind_compiler_projection_backend *backends,
    size_t backend_count) {
  size_t i;
  if (request_count == 0u ||
      !databind_compiler_projection_selection_valid(
          requests, request_count, backends, backend_count))
    return 0;
  for (i = 0u; i < request_count; ++i) {
    const databind_compiler_projection_backend *backend =
        find_backend(backends, backend_count, requests[i].id);
    if (backend == NULL ||
        backend->output_policy != DATABIND_COMPILER_OUTPUT_STAGED_SINGLE ||
        requests[i].output == NULL || requests[i].output[0] == '\0')
      return 0;
  }
  return 1;
}

int databind_compiler_projection_run(
    const databind_compiler_projection_input *input,
    const databind_compiler_projection_request *requests,
    size_t request_count,
    const databind_compiler_projection_backend *backends,
    size_t backend_count) {
  size_t i;

  if (input == NULL || input->contract == NULL ||
      !databind_compiler_projection_selection_valid(
          requests, request_count, backends, backend_count))
    return -1;

  for (i = 0u; i < request_count; ++i) {
    const databind_compiler_projection_backend *backend =
        find_backend(backends, backend_count, requests[i].id);
    if (backend->generate(input, &requests[i],
                          backend->context) != 0) {
      fprintf(
          stderr,
          "salts-idlc: projection backend '%s' failed for output '%s'\n",
          backend->name != NULL ? backend->name : "<unnamed>",
          requests[i].output != NULL ? requests[i].output : "<none>");
      return -1;
    }
  }
  return 0;
}

int databind_compiler_create_temporary_output(
    const char *output_path,
    char **out_temporary_path,
    FILE **out_file) {
  static const char temporary_prefix[] = ".tbe.";
  static const char temporary_suffix[] = ".tmp";
  size_t output_length;
  size_t directory_length = 0u;
  const size_t prefix_length = sizeof(temporary_prefix) - 1u;
  const size_t suffix_length = sizeof(temporary_suffix);
  const size_t uuid_length = SALTS_UUID_STRING_LENGTH;
  size_t path_length;
  unsigned attempt;

  if (!output_path || !out_temporary_path || !out_file) return -1;
  output_length = strlen(output_path);
  for (size_t index = 0u; index < output_length; ++index)
    if (output_path[index] == '/' || output_path[index] == '\\')
      directory_length = index + 1u;

  /* Keep the temporary file in the destination directory so rename remains
   * atomic, without appending another unique suffix to the full destination
   * name so nested names stay below the legacy Windows path limit. */
  if (directory_length >
      SIZE_MAX - prefix_length - uuid_length - suffix_length) {
    return -1;
  }
  *out_temporary_path = NULL;
  *out_file = NULL;
  path_length = directory_length + prefix_length + uuid_length + suffix_length;

  for (attempt = 0; attempt < DATABIND_COMPILER_TEMP_OUTPUT_ATTEMPTS; ++attempt) {
    uuid_t uuid;
    char uuid_text[SALTS_UUID_STRING_SIZE];
    char *temporary_path;
    FILE *file;
    int descriptor;

    if (uuid_v4_generate(uuid) != SALTS_OK ||
        uuid_format(uuid, uuid_text, sizeof(uuid_text)) != SALTS_OK) {
      return -1;
    }
    temporary_path = (char *)malloc(path_length);
    if (!temporary_path) return -1;
    memcpy(temporary_path, output_path, directory_length);
    memcpy(temporary_path + directory_length, temporary_prefix, prefix_length);
    memcpy(temporary_path + directory_length + prefix_length, uuid_text, uuid_length);
    memcpy(temporary_path + directory_length + prefix_length + uuid_length,
           temporary_suffix, suffix_length);

    descriptor = databind_compiler_open(temporary_path,
                                        DATABIND_COMPILER_TEMP_OPEN_FLAGS,
                                        DATABIND_COMPILER_TEMP_OPEN_MODE);
    if (descriptor < 0) {
      free(temporary_path);
      if (errno == EEXIST) continue;
      return -1;
    }
    file = databind_compiler_fdopen(descriptor, "wb");
    if (!file) {
#ifdef _WIN32
      _close(descriptor);
#else
      close(descriptor);
#endif
      fs_unlink(temporary_path);
      free(temporary_path);
      return -1;
    }
    *out_temporary_path = temporary_path;
    *out_file = file;
    return 0;
  }
  return -1;
}

static int compiler_txn_unlink(const char *path) {
  if (path == NULL) return 0;
  if (fs_access(path, SALTS_FS_ACCESS_EXISTS) != 0) return 0;
  if (fs_unlink(path) == SALTS_OK) return 0;
  fprintf(stderr, "Failed to remove compiler transaction file: %s\n", path);
  return -1;
}

static int compiler_txn_reserve(const char *final_path, char **out_path) {
  FILE *file = NULL;
  if (final_path == NULL || final_path[0] == '\0' || out_path == NULL ||
      databind_compiler_create_temporary_output(final_path, out_path, &file) != 0)
    return -1;
  if (fclose(file) != 0) {
    fprintf(stderr, "Failed to close reserved transaction file: %s\n",
            *out_path);
    return -1;
  }
  return 0;
}

static int compiler_txn_same_path(const char *a, const char *b) {
  if (a == NULL || b == NULL) return 0;
#ifdef _WIN32
  while (*a != '\0' && *b != '\0') {
    unsigned char x = (unsigned char)*a++;
    unsigned char y = (unsigned char)*b++;
    if (x == '\\') x = '/';
    if (y == '\\') y = '/';
    if (x >= 'A' && x <= 'Z') x = (unsigned char)(x - 'A' + 'a');
    if (y >= 'A' && y <= 'Z') y = (unsigned char)(y - 'A' + 'a');
    if (x != y) return 0;
  }
  return *a == *b;
#else
  return strcmp(a, b) == 0;
#endif
}

int databind_compiler_output_txn_add(
    databind_compiler_output_txn *txn,
    const char *final_path) {
  databind_compiler_staged_output *output;
  size_t i;
  if (txn == NULL || final_path == NULL || final_path[0] == '\0' ||
      txn->count >= DATABIND_COMPILER_TXN_OUTPUT_LIMIT)
    return -1;
  for (i = 0u; i < txn->count; ++i)
    if (compiler_txn_same_path(txn->items[i].final_path, final_path)) {
      fprintf(stderr, "Duplicate generated transaction output: %s\n", final_path);
      return -1;
    }
  output = &txn->items[txn->count++];
  output->final_path = final_path;
  if (compiler_txn_reserve(final_path, &output->staging_path) != 0) {
    fprintf(stderr, "Failed to stage compiler output: %s\n", final_path);
    return -1;
  }
  return 0;
}

int databind_compiler_output_txn_abort(
    databind_compiler_output_txn *txn) {
  size_t i;
  int failed = 0;
  if (txn == NULL) return -1;
  for (i = txn->count; i > 0u; --i) {
    databind_compiler_staged_output *item = &txn->items[i - 1u];
    if (item->published && compiler_txn_unlink(item->final_path) != 0)
      failed = 1;
    if (item->original_moved) {
      if (fs_rename(item->backup_path, item->final_path) != SALTS_OK) {
        fprintf(stderr,
                "Failed restoring original %s; recover from %s\n",
                item->final_path, item->backup_path);
        failed = 1;
      } else {
        item->original_moved = 0;
      }
    }
    if (compiler_txn_unlink(item->staging_path) != 0)
      failed = 1;
    if (item->backup_reserved && !item->original_moved &&
        compiler_txn_unlink(item->backup_path) != 0)
      failed = 1;
    free(item->staging_path);
    free(item->backup_path);
  }
  *txn = (databind_compiler_output_txn){0};
  return failed ? -1 : 0;
}

int databind_compiler_output_txn_commit(
    databind_compiler_output_txn *txn) {
  size_t i;
  int cleanup_failed = 0;
  if (txn == NULL || txn->count == 0u) return -1;

  for (i = 0u; i < txn->count; ++i) {
    databind_compiler_staged_output *item = &txn->items[i];
    struct stat info;
    if (item->staging_path == NULL || stat(item->staging_path, &info) != 0) {
      fprintf(stderr, "Missing staged compiler output: %s\n", item->final_path);
      goto rollback;
    }
#ifdef _WIN32
    if ((info.st_mode & _S_IFMT) != _S_IFREG) {
#else
    if (!S_ISREG(info.st_mode)) {
#endif
      fprintf(stderr, "Staged compiler output is not a regular file: %s\n",
              item->final_path);
      goto rollback;
    }
    if (stat(item->final_path, &info) != 0) {
      if (errno != ENOENT) {
        fprintf(stderr, "Failed to inspect output: %s\n", item->final_path);
        goto rollback;
      }
      continue;
    }
#ifdef _WIN32
    if ((info.st_mode & _S_IFMT) != _S_IFREG) {
#else
    if (!S_ISREG(info.st_mode)) {
#endif
      fprintf(stderr, "Compiler output is not a regular file: %s\n",
              item->final_path);
      goto rollback;
    }
#ifndef _WIN32
    if (chmod(item->staging_path, (mode_t)(info.st_mode & 0777)) != 0) {
      fprintf(stderr, "Failed to preserve output permissions: %s\n",
              item->final_path);
      goto rollback;
    }
#endif
    item->had_original = 1;
    if (compiler_txn_reserve(item->final_path, &item->backup_path) != 0) {
      item->backup_reserved = item->backup_path != NULL;
      fprintf(stderr, "Failed to reserve output backup: %s\n",
              item->final_path);
      goto rollback;
    }
    item->backup_reserved = 1;
  }

  for (i = 0u; i < txn->count; ++i) {
    databind_compiler_staged_output *item = &txn->items[i];
    if (item->had_original) {
      if (fs_rename(item->final_path, item->backup_path) != SALTS_OK) {
        fprintf(stderr, "Failed to back up output: %s\n", item->final_path);
        goto rollback;
      }
      item->original_moved = 1;
    }
  }

  for (i = 0u; i < txn->count; ++i) {
    databind_compiler_staged_output *item = &txn->items[i];
    if (fs_rename(item->staging_path, item->final_path) != SALTS_OK) {
      fprintf(stderr, "Failed to publish output: %s\n", item->final_path);
      goto rollback;
    }
    item->published = 1;
  }

  for (i = 0u; i < txn->count; ++i) {
    databind_compiler_staged_output *item = &txn->items[i];
    if (item->backup_reserved && compiler_txn_unlink(item->backup_path) != 0)
      cleanup_failed = 1;
    free(item->staging_path);
    free(item->backup_path);
  }
  *txn = (databind_compiler_output_txn){0};
  return cleanup_failed ? -1 : 0;

rollback:
  if (databind_compiler_output_txn_abort(txn) != 0)
    fprintf(stderr, "Compiler transaction rollback was incomplete\n");
  return -1;
}

int databind_compiler_output_stage_reserved_empty(const char *path) {
  struct stat info;
  if (path == NULL || path[0] == '\0' || stat(path, &info) != 0) return 0;
#ifdef _WIN32
  return (info.st_mode & _S_IFMT) == _S_IFREG && info.st_size == 0;
#else
  return S_ISREG(info.st_mode) && info.st_size == 0;
#endif
}

int databind_compiler_output_close_file(FILE **file) {
  int ok = 1;
  if (file == NULL || *file == NULL) return 0;
  if (fflush(*file) != 0) ok = 0;
  if (fclose(*file) != 0) ok = 0;
  *file = NULL;
  return ok;
}
