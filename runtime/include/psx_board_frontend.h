#ifndef PSX_BOARD_FRONTEND_H
#define PSX_BOARD_FRONTEND_H
#ifdef __cplusplus
extern "C" {
#endif
enum { PSX_BOARD_INPUT_AUX=0, PSX_BOARD_INPUT_GAME=1, PSX_BOARD_INPUT_BIOS=2 };
typedef struct PsxBoardInputInfo {
    const char *id,*label,*patterns,*path,*status;
    int role,verified;
} PsxBoardInputInfo;
/* Host input lifecycle, available before hardware initialization. Metadata
 * comes from the game consumer; no callback opens dialogs or executes guest
 * code. Paths and status pointers are borrowed until the next mutation. */
typedef struct PsxBoardFrontend {
    int (*configure)(const char *manifest,const char *private_directory);
    int (*input_count)(void);
    int (*input_info)(int,PsxBoardInputInfo *);
    int (*set_input)(const char *id,const char *original_path);
    int (*prepare)(void);
    const char *(*bios_path)(void);
    const char *(*error)(void);
} PsxBoardFrontend;
#ifdef __cplusplus
}
#endif
#endif
