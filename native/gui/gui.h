#ifndef COSMIC_GUI_H
#define COSMIC_GUI_H

#include "cb.h"

/* .cgui form description (v1) */
typedef struct {
    char *id;
    char *type; /* label | button | textbox | checkbox */
    char *text;
    int x, y, width, height;
    char *on_click;
    char *on_change;
} GuiControl;

typedef struct {
    int version;
    char *name;
    char *title;
    int width, height;
    GuiControl *controls;
    int ncontrols;
} GuiForm;

GuiForm *gui_form_parse(const char *json, char **err);
void gui_form_free(GuiForm *form);
GuiControl *gui_form_find(GuiForm *form, const char *id);

typedef struct {
    char id[64];
    int event; /* 0 = click, 1 = change */
} GuiEvent;

/* platform layer: 0 = success, -1 = error (message in *err) */
int gui_platform_open(GuiForm *form, char **err);
int gui_platform_pump(GuiEvent *ev); /* 0 none, 1 event, 2 closed */
void gui_platform_wait(void);
void gui_platform_close(void);
const char *gui_platform_get(const char *id);
int gui_platform_set(const char *id, const char *text);
int gui_platform_available(void);

#endif
