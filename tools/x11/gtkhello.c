/* A GTK 3 window built without GTK's headers: just the calls it makes. */
#include <stdio.h>
typedef void *P;
extern void gtk_init(int *, char ***);
extern P gtk_window_new(int);
extern void gtk_window_set_title(P, const char *);
extern void gtk_window_set_default_size(P, int, int);
extern void gtk_window_move(P, int, int);
extern P gtk_box_new(int, int);
extern P gtk_label_new(const char *);
extern P gtk_button_new_with_label(const char *);
extern P gtk_entry_new(void);
extern void gtk_container_add(P, P);
extern void gtk_box_pack_start(P, P, int, int, unsigned);
extern void gtk_widget_show_all(P);
extern void gtk_label_set_text(P, const char *);
extern void gtk_main(void);
extern void gtk_main_quit(void);
extern unsigned long g_signal_connect_data(P, const char *, void (*)(void), P, P, int);
static P label;
static int clicks;
static void clicked(P b, P d) { (void)b; (void)d; char t[64]; snprintf(t, sizeof t, "clicked %d", ++clicks); gtk_label_set_text(label, t); printf("%s\n", t); fflush(stdout); }
int main(int argc, char **argv)
{
    gtk_init(&argc, &argv);
    P w = gtk_window_new(0);
    gtk_window_set_title(w, "GTK on Ditto");
    gtk_window_set_default_size(w, 400, 200);
    gtk_window_move(w, 100, 100);
    P box = gtk_box_new(1, 8);
    label = gtk_label_new("Hello from GTK 3");
    P b = gtk_button_new_with_label("Click me");
    P e = gtk_entry_new();
    gtk_box_pack_start(box, label, 1, 1, 0);
    gtk_box_pack_start(box, e, 0, 0, 0);
    gtk_box_pack_start(box, b, 1, 1, 0);
    gtk_container_add(w, box);
    g_signal_connect_data(b, "clicked", (void (*)(void))clicked, 0, 0, 0);
    g_signal_connect_data(w, "destroy", (void (*)(void))gtk_main_quit, 0, 0, 0);
    gtk_widget_show_all(w);
    printf("gtk window up\n"); fflush(stdout);
    gtk_main();
    return 0;
}
