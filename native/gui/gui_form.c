/* .cgui JSON form model (form_version 1). */
#include "gui.h"

static int read_int(const JVal *obj, const char *key, int fallback) {
    JVal *v = json_obj_get(obj, key);
    if (!v || v->type != J_NUM) return fallback;
    return (int)v->num;
}

static char *read_str(const JVal *obj, const char *key) {
    JVal *v = json_obj_get(obj, key);
    const char *s = v ? json_str(v) : NULL;
    return s ? xstrdup(s) : NULL;
}

GuiForm *gui_form_parse(const char *json, char **err) {
    if (err) *err = NULL;
    char *jerr = NULL;
    JVal *doc = json_parse(json, &jerr);
    if (!doc) {
        if (err) {
            char buf[256];
            snprintf(buf, sizeof(buf), "%s", jerr ? jerr : "invalid JSON");
            *err = xstrdup(buf);
        }
        free(jerr);
        return NULL;
    }
    GuiForm *form = xcalloc(1, sizeof(GuiForm));
    if (doc->type != J_OBJ) {
        if (err) *err = xstrdup("form root must be a JSON object");
        json_free(doc);
        free(form);
        return NULL;
    }
    form->version = read_int(doc, "form_version", 1);
    if (form->version != 1) {
        if (err) {
            char buf[64];
            snprintf(buf, sizeof(buf), "unsupported form_version %d", form->version);
            *err = xstrdup(buf);
        }
        json_free(doc);
        free(form);
        return NULL;
    }
    form->name = read_str(doc, "name");
    if (!form->name) form->name = xstrdup("form");
    form->title = read_str(doc, "title");
    if (!form->title) form->title = xstrdup(form->name);
    form->width = read_int(doc, "width", 480);
    form->height = read_int(doc, "height", 320);
    if (form->width < 80) form->width = 80;
    if (form->height < 60) form->height = 60;

    JVal *controls = json_obj_get(doc, "controls");
    if (controls && controls->type == J_ARR) {
        form->controls = xcalloc(controls->n ? controls->n : 1, sizeof(GuiControl));
        for (size_t i = 0; i < controls->n; i++) {
            JVal *c = controls->items[i];
            if (!c || c->type != J_OBJ) continue;
            GuiControl *gc = &form->controls[form->ncontrols];
            memset(gc, 0, sizeof(*gc));
            gc->id = read_str(c, "id");
            if (!gc->id) gc->id = xstrdup("");
            gc->type = read_str(c, "type");
            if (!gc->type) gc->type = xstrdup("label");
            gc->text = read_str(c, "text");
            if (!gc->text) gc->text = xstrdup("");
            gc->x = read_int(c, "x", 0);
            gc->y = read_int(c, "y", 0);
            gc->width = read_int(c, "width", 120);
            gc->height = read_int(c, "height", 24);
            gc->on_click = read_str(c, "on_click");
            gc->on_change = read_str(c, "on_change");
            form->ncontrols++;
        }
    }
    json_free(doc);
    return form;
}

void gui_form_free(GuiForm *form) {
    if (!form) return;
    for (int i = 0; i < form->ncontrols; i++) {
        free(form->controls[i].id);
        free(form->controls[i].type);
        free(form->controls[i].text);
        free(form->controls[i].on_click);
        free(form->controls[i].on_change);
    }
    free(form->controls);
    free(form->name);
    free(form->title);
    free(form);
}

GuiControl *gui_form_find(GuiForm *form, const char *id) {
    if (!form || !id) return NULL;
    for (int i = 0; i < form->ncontrols; i++) {
        if (strcmp(form->controls[i].id, id) == 0) return &form->controls[i];
    }
    return NULL;
}
