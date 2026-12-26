#ifndef VOXELTERM_AUTH_H
#define VOXELTERM_AUTH_H

#include "voxelterm.h"

int auth_device_code_login(AuthResult *out);
int auth_restore_or_login(AuthResult *out);
int auth_verify_token(void);

#endif