/* Siu unified status codes (docs/07 sec 4)
 * SIU_OK  = 0 success
 * SIU_ERR = 1 failure; failure details are kept in DiagList or the VM's diagnostic object
 * Note: do not use S_OK/S_ERR - S_OK is a macro in the Windows SDK and would cause a name conflict.
 */
#ifndef SIU_STATUS_H
#define SIU_STATUS_H

typedef enum Status {
    SIU_OK  = 0,
    SIU_ERR = 1
} Status;

#endif /* SIU_STATUS_H */
