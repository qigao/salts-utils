#include "error.plugin.h"

int databind_11_ErrorPlugin_5_Store_4_Read(
    const Request_t *request,
    Response_t *response,
    databind_11_ErrorPlugin_5_Store_4_Read__error *error) {
  if (request == NULL || response == NULL || error == NULL) return -1;

  *error = (databind_11_ErrorPlugin_5_Store_4_Read__error){0};

  if (request->id == 7u) {
    error->tag = databind_11_ErrorPlugin_5_Store_4_Read__error_error_1;
    error->as.error_1.id = request->id;
    return 0;
  }

  if (request->id == 99u)
    return -9;

  response->value = request->id * 10u;
  return 0;
}
