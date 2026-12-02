// wsmllaunch — the target of every Mac app's Linux .desktop launcher and MIME association.
//
// Ensures the wsmld background daemon is running, dispatches app launches or .dmg/.pkg/.zip/.app
// installs with a native GTK3 progress dialog, and provides an XDG Desktop Portal file picker
// helper (--pick-file) for wsmld.
//
//   wsmllaunch <bundle-id>          open an installed Mac app
//   wsmllaunch --install <file>     install a .dmg/.pkg/.mpkg/.zip/.app (File Manager double-click)
//   wsmllaunch --background         start WSML's daemon at login (warms the runtime)
//   wsmllaunch --pick-file          open native XDG portal file chooser and print path to stdout

#include "wsm/paths.hpp"

#include <gtk/gtk.h>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>

namespace fs = std::filesystem;

namespace {

void sleep_ms(int ms) {
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

int connect_wsmd() {
    int s = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, IPPROTO_TCP);
    if (s < 0) return -1;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(17421);
    ::inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
    if (::connect(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) {
        ::close(s);
        return -1;
    }
    return s;
}

bool ensure_service() {
    int s = connect_wsmd();
    if (s >= 0) { ::close(s); return true; }
    std::string appimage = wsm::core::env_str("APPIMAGE");
    bool use_appimage = (!appimage.empty() && ::access(appimage.c_str(), X_OK) == 0);
    std::string daemon_bin = use_appimage ? appimage : wsm::core::resolve_internal_bin("wsmld");
    if (::access(daemon_bin.c_str(), X_OK) != 0) return false;

    pid_t p1 = ::fork();
    if (p1 == 0) {
        ::setsid();
        pid_t p2 = ::fork();
        if (p2 == 0) {
            int dn = ::open("/dev/null", O_RDWR);
            if (dn >= 0) {
                ::dup2(dn, STDIN_FILENO);
                ::dup2(dn, STDOUT_FILENO);
                ::dup2(dn, STDERR_FILENO);
                ::close(dn);
            }
            if (use_appimage) {
                ::unsetenv("APPDIR");
                ::unsetenv("WSML_BUNDLE_ROOT");
                ::unsetenv("ARGV0");
                ::unsetenv("OWD");
                ::execl(daemon_bin.c_str(), daemon_bin.c_str(), "--daemon", static_cast<char*>(nullptr));
            } else {
                ::execl(daemon_bin.c_str(), daemon_bin.c_str(), static_cast<char*>(nullptr));
            }
            ::_exit(127);
        }
        ::_exit(0);
    } else if (p1 > 0) {
        int st = 0;
        ::waitpid(p1, &st, 0);
    }

    for (int i = 0; i < 100; ++i) {
        sleep_ms(100);
        s = connect_wsmd();
        if (s >= 0) { ::close(s); return true; }
    }
    return false;
}

std::string post(const std::string& path, const std::string& body) {
    int s = connect_wsmd();
    if (s < 0) return {};
    struct timeval tv{60, 0};
    ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    std::string req = "POST " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: text/plain\r\nContent-Length: " +
                      std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
    (void)::send(s, req.data(), req.size(), MSG_NOSIGNAL);
    std::string resp;
    char buf[4096];
    ssize_t n = 0;
    while ((n = ::recv(s, buf, sizeof(buf), 0)) > 0) resp.append(buf, static_cast<size_t>(n));
    ::close(s);
    auto p = resp.find("\r\n\r\n");
    return p == std::string::npos ? resp : resp.substr(p + 4);
}

std::string get(const std::string& path) {
    int s = connect_wsmd();
    if (s < 0) return {};
    struct timeval tv{10, 0};
    ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    std::string req = "GET " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
    (void)::send(s, req.data(), req.size(), MSG_NOSIGNAL);
    std::string resp;
    char buf[4096];
    ssize_t n = 0;
    while ((n = ::recv(s, buf, sizeof(buf), 0)) > 0) resp.append(buf, static_cast<size_t>(n));
    ::close(s);
    auto p = resp.find("\r\n\r\n");
    return p == std::string::npos ? resp : resp.substr(p + 4);
}

std::string json_field(const std::string& json, const std::string& key) {
    auto k = json.find("\"" + key + "\":\"");
    if (k == std::string::npos) return {};
    k += key.size() + 4;
    std::string out;
    for (size_t i = k; i < json.size(); ++i) {
        if (json[i] == '\\' && i + 1 < json.size()) {
            out.push_back(json[++i]);
        } else if (json[i] == '"') {
            break;
        } else {
            out.push_back(json[i]);
        }
    }
    return out;
}

int json_int(const std::string& json, const std::string& key) {
    auto k = json.find("\"" + key + "\":");
    return k == std::string::npos ? 0 : std::atoi(json.c_str() + k + key.size() + 3);
}

bool init_gtk_once(int& argc, char**& argv) {
    static bool initialized = false;
    static bool ok = false;
    if (!initialized) {
        initialized = true;
        g_set_prgname("wsml");
        g_set_application_name("WSML");
        ok = gtk_init_check(&argc, &argv) == TRUE;
        if (ok) {
            if (GtkSettings* st = gtk_settings_get_default()) {
                g_object_set(st, "gtk-application-prefer-dark-theme", TRUE, nullptr);
            }
        }
    }
    return ok;
}

void error_box(int& argc, char**& argv, const std::string& msg) {
    if (init_gtk_once(argc, argv)) {
        GtkWidget* dlg = gtk_message_dialog_new(nullptr, GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING,
                                                GTK_BUTTONS_OK, "%s", msg.c_str());
        gtk_window_set_title(GTK_WINDOW(dlg), "WSML");
        gtk_dialog_run(GTK_DIALOG(dlg));
        gtk_widget_destroy(dlg);
    } else {
        std::cerr << "[wsml] " << msg << "\n";
    }
}

int run_pick_file(int& argc, char**& argv) {
    if (!init_gtk_once(argc, argv)) return 1;
    GtkFileChooserNative* dlg = gtk_file_chooser_native_new(
        "Select a macOS Application (.dmg, .pkg, .zip)",
        nullptr,
        GTK_FILE_CHOOSER_ACTION_OPEN,
        "_Install",
        "_Cancel");

    GtkFileFilter* mac_filter = gtk_file_filter_new();
    gtk_file_filter_set_name(mac_filter, "macOS Apps & Installers (*.dmg, *.pkg, *.mpkg, *.zip, *.tgz)");
    for (const char* pat : {"*.dmg", "*.DMG", "*.pkg", "*.PKG", "*.mpkg", "*.zip", "*.ZIP", "*.tgz", "*.tar.gz"}) {
        gtk_file_filter_add_pattern(mac_filter, pat);
    }
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dlg), mac_filter);

    GtkFileFilter* all_filter = gtk_file_filter_new();
    gtk_file_filter_set_name(all_filter, "All Files");
    gtk_file_filter_add_pattern(all_filter, "*");
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dlg), all_filter);

    gint res = gtk_native_dialog_run(GTK_NATIVE_DIALOG(dlg));
    if (res == GTK_RESPONSE_ACCEPT) {
        char* fn = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dlg));
        if (fn) {
            std::cout << fn << std::endl;
            g_free(fn);
            g_object_unref(dlg);
            return 0;
        }
    }
    g_object_unref(dlg);
    return 2;
}

struct InstallUi {
    GtkWidget* window = nullptr;
    GtkWidget* bar = nullptr;
    GtkWidget* stage_lbl = nullptr;
    std::string result;
    bool closed_by_user = false;
};

gboolean poll_install_cb(gpointer data) {
    auto* ui = static_cast<InstallUi*>(data);
    if (ui->closed_by_user) return G_SOURCE_REMOVE;
    std::string st = get("/api/apps/install/status");
    if (st.empty()) return G_SOURCE_CONTINUE;

    int pct = json_int(st, "percent");
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(ui->bar), pct / 100.0);
    std::string stage = json_field(st, "stage");
    if (!stage.empty()) gtk_label_set_text(GTK_LABEL(ui->stage_lbl), stage.c_str());

    if (st.find("\"done\":true") != std::string::npos) {
        ui->result = st;
        gtk_widget_destroy(ui->window);
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

int install_package(int& argc, char**& argv, std::string file) {
    if (file.rfind("file://", 0) == 0) {
        gchar* local = g_filename_from_uri(file.c_str(), nullptr, nullptr);
        if (local) {
            file = local;
            g_free(local);
        }
    }
    std::string name = fs::path(file).filename().string();
    std::string r = post("/api/apps/install", file);
    if (r.empty()) { error_box(argc, argv, "WSML's background service didn't respond."); return 1; }
    if (r.find("\"ok\":false") != std::string::npos) {
        std::string err = json_field(r, "error");
        error_box(argc, argv, err.empty() ? "Couldn't start installation." : err);
        return 1;
    }

    if (init_gtk_once(argc, argv)) {
        InstallUi ui;
        ui.window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
        gtk_window_set_title(GTK_WINDOW(ui.window), "WSML");
        gtk_window_set_default_size(GTK_WINDOW(ui.window), 420, 150);
        gtk_window_set_resizable(GTK_WINDOW(ui.window), FALSE);
        gtk_container_set_border_width(GTK_CONTAINER(ui.window), 20);

        GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
        gtk_container_add(GTK_CONTAINER(ui.window), box);

        std::string heading = "<b>Installing " + name + "</b>";
        GtkWidget* title_lbl = gtk_label_new(nullptr);
        gtk_label_set_markup(GTK_LABEL(title_lbl), heading.c_str());
        gtk_widget_set_halign(title_lbl, GTK_ALIGN_START);
        gtk_box_pack_start(GTK_BOX(box), title_lbl, FALSE, FALSE, 0);

        ui.stage_lbl = gtk_label_new("Getting ready…");
        gtk_widget_set_halign(ui.stage_lbl, GTK_ALIGN_START);
        gtk_box_pack_start(GTK_BOX(box), ui.stage_lbl, FALSE, FALSE, 0);

        ui.bar = gtk_progress_bar_new();
        gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(ui.bar), 0.05);
        gtk_box_pack_start(GTK_BOX(box), ui.bar, FALSE, FALSE, 4);

        GtkWidget* foot_lbl = gtk_label_new("You can close this window; installation continues in the background.");
        gtk_widget_set_halign(foot_lbl, GTK_ALIGN_START);
        gtk_widget_set_opacity(foot_lbl, 0.7);
        gtk_box_pack_start(GTK_BOX(box), foot_lbl, FALSE, FALSE, 0);

        g_signal_connect(ui.window, "destroy", G_CALLBACK(+[](GtkWidget*, gpointer d) {
            auto* u = static_cast<InstallUi*>(d);
            u->closed_by_user = true;
            gtk_main_quit();
        }), &ui);

        g_timeout_add(300, poll_install_cb, &ui);
        gtk_widget_show_all(ui.window);
        gtk_main();

        if (!ui.result.empty() && ui.result.find("\"ok\":false") != std::string::npos) {
            error_box(argc, argv, json_field(ui.result, "error"));
            return 1;
        }
        return 0;
    }

    for (int i = 0; i < 3600; ++i) {
        sleep_ms(1000);
        std::string st = get("/api/apps/install/status");
        if (st.find("\"done\":true") != std::string::npos) {
            if (st.find("\"ok\":false") != std::string::npos) {
                std::cerr << "[wsml] " << json_field(st, "error") << "\n";
                return 1;
            }
            return 0;
        }
    }
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    ::signal(SIGPIPE, SIG_IGN);
    if (argc < 2) {
        error_box(argc, argv, "This shortcut doesn't name an app. Remove it and add the app again in WSML.");
        return 2;
    }

    std::string arg1 = argv[1];
    if (arg1 == "--pick-file") {
        return run_pick_file(argc, argv);
    }
    if (arg1 == "--background") {
        ensure_service();
        return 0;
    }
    if (arg1 == "--install" || arg1 == "open") {
        if (argc < 3) return 2;
        if (!ensure_service()) {
            error_box(argc, argv, "WSML's background service couldn't start.");
            return 1;
        }
        return install_package(argc, argv, argv[2]);
    }

    std::string id = arg1;
    if (arg1 == "--launch") {
        if (argc < 3) return 2;
        id = argv[2];
    }

    if (!ensure_service()) {
        error_box(argc, argv, "The macOS runtime service couldn't start. Open WSML to check setup.");
        return 1;
    }

    std::string r = post("/api/apps/launch", id);
    if (r.empty()) {
        error_box(argc, argv, "The macOS runtime didn't respond. Open WSML to see what's wrong.");
        return 1;
    }
    if (r.find("\"ok\":false") != std::string::npos) {
        std::string e = json_field(r, "error");
        error_box(argc, argv, e.empty() ? "The app couldn't be opened." : e);
        return 1;
    }
    return 0;
}
