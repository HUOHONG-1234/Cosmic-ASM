/* cosmic-setup: Cosmic ASM 原生安装器（v11.1）。
 *
 * 内嵌 cosmic.exe / cosmicc.exe / cosmicvm.exe / cosp.exe / libcosmic_core.dll 与 LICENSE，
 * 支持交互安装、静默安装、可选 PATH/开始菜单快捷方式、以及 --uninstall 卸载。
 *
 * 交互：cosmic-setup.exe
 * 静默：cosmic-setup.exe /S /ACCEPT-LICENSE [/D=<目录>] [/NOPATH] [/NOSHORTCUT]
 * 卸载：cosmic-setup.exe /S /UNINSTALL [/D=<目录>]
 */
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define COBJMACROS
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <objbase.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "../common/cb.h"
#include "payload.inc"

#define SETUP_VERSION "6.0.0"
#define APP_NAME "Cosmic ASM"
#define APP_PUBLISHER "Aya"

#define UNINSTALL_SUBKEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\CosmicASM"
#define APP_SUBKEY L"Software\\CosmicASM"
#define ENVIRONMENT_SUBKEY L"Environment"
#define PATH_MARKER_NAME L"PathEntry"

typedef struct {
    const char *file_name;
    const unsigned char *data;
    size_t size;
} PayloadFile;

static const PayloadFile PAYLOAD[] = {
    { "cosmic.exe", payload_cosmic, payload_cosmic_size },
    { "cosmicc.exe", payload_cosmicc, payload_cosmicc_size },
    { "cosmicvm.exe", payload_cosmicvm, payload_cosmicvm_size },
    { "cosp.exe", payload_cosp, payload_cosp_size },
    { "libcosmic_core.dll", payload_libcosmic_core, payload_libcosmic_core_size },
    { "LICENSE.txt", payload_license, payload_license_size },
};
#define PAYLOAD_COUNT (sizeof(PAYLOAD) / sizeof(PAYLOAD[0]))

/* ---------- 宽字符小工具 ---------- */

static wchar_t *wide_dup(const wchar_t *text) {
    size_t length = text ? wcslen(text) : 0;
    wchar_t *copy = (wchar_t *)xmalloc((length + 1) * sizeof(wchar_t));
    if (length) memcpy(copy, text, length * sizeof(wchar_t));
    copy[length] = L'\0';
    return copy;
}

static wchar_t *widen(const char *text) {
    int count = MultiByteToWideChar(CP_UTF8, 0, text, -1, NULL, 0);
    if (count <= 0) return wide_dup(L"");
    wchar_t *buffer = (wchar_t *)xmalloc((size_t)count * sizeof(wchar_t));
    MultiByteToWideChar(CP_UTF8, 0, text, -1, buffer, count);
    return buffer;
}

static char *narrow(const wchar_t *text) {
    if (!text) return xstrdup("");
    int count = WideCharToMultiByte(CP_UTF8, 0, text, -1, NULL, 0, NULL, NULL);
    if (count <= 0) return xstrdup("");
    char *buffer = (char *)xmalloc((size_t)count);
    WideCharToMultiByte(CP_UTF8, 0, text, -1, buffer, count, NULL, NULL);
    return buffer;
}

typedef struct {
    wchar_t *data;
    size_t len;
    size_t cap;
} WBuf;

static void wb_init(WBuf *buffer) {
    buffer->cap = 64;
    buffer->len = 0;
    buffer->data = (wchar_t *)xmalloc(buffer->cap * sizeof(wchar_t));
    buffer->data[0] = L'\0';
}

static void wb_free(WBuf *buffer) {
    free(buffer->data);
    buffer->data = NULL;
    buffer->len = buffer->cap = 0;
}

static void wb_add(WBuf *buffer, const wchar_t *text, size_t length) {
    while (buffer->len + length + 1 > buffer->cap) {
        buffer->cap *= 2;
        buffer->data = (wchar_t *)xrealloc(buffer->data, buffer->cap * sizeof(wchar_t));
    }
    if (length) memcpy(buffer->data + buffer->len, text, length * sizeof(wchar_t));
    buffer->len += length;
    buffer->data[buffer->len] = L'\0';
}

static void wb_adds(WBuf *buffer, const wchar_t *text) {
    wb_add(buffer, text, wcslen(text));
}

static wchar_t *wjoin(const wchar_t *directory, const wchar_t *name) {
    size_t directory_length = wcslen(directory);
    while (directory_length > 0 &&
           (directory[directory_length - 1] == L'\\' || directory[directory_length - 1] == L'/')) {
        --directory_length;
    }
    WBuf buffer;
    wb_init(&buffer);
    wb_add(&buffer, directory, directory_length);
    wb_add(&buffer, L"\\", 1);
    wb_adds(&buffer, name);
    wchar_t *joined = buffer.data;
    buffer.data = NULL;
    wb_free(&buffer);
    return joined;
}

static int trim_backslash(wchar_t *path) {
    size_t length = wcslen(path);
    while (length > 3 && (path[length - 1] == L'\\' || path[length - 1] == L'/')) {
        path[--length] = L'\0';
    }
    return (int)length;
}

/* ---------- 文件系统 ---------- */

static int ensure_directory(const wchar_t *path) {
    size_t length = wcslen(path);
    if (length == 0) return -1;
    wchar_t *buffer = wide_dup(path);
    for (size_t index = 3; buffer[index]; ++index) {
        if (buffer[index] == L'\\' || buffer[index] == L'/') {
            wchar_t saved = buffer[index];
            buffer[index] = L'\0';
            CreateDirectoryW(buffer, NULL);
            buffer[index] = saved;
        }
    }
    BOOL created = CreateDirectoryW(buffer, NULL);
    int ok = created || GetLastError() == ERROR_ALREADY_EXISTS;
    free(buffer);
    return ok ? 0 : -1;
}

static int write_bytes(const wchar_t *path, const unsigned char *data, size_t size) {
    HANDLE file = CreateFileW(
        path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL
    );
    if (file == INVALID_HANDLE_VALUE) return -1;
    DWORD written = 0;
    int ok = size == 0;
    if (!ok && size <= 0xFFFFFFFFu) {
        ok = WriteFile(file, data, (DWORD)size, &written, NULL) && written == (DWORD)size;
    }
    CloseHandle(file);
    if (!ok) DeleteFileW(path);
    return ok ? 0 : -1;
}

static int remove_directory_if_empty(const wchar_t *path) {
    return RemoveDirectoryW(path) ? 0 : -1;
}

/* ---------- 注册表 ---------- */

static wchar_t *reg_get_string(
    HKEY root, const wchar_t *subkey, const wchar_t *name, DWORD *type_out
) {
    HKEY key;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &key) != ERROR_SUCCESS) return NULL;
    DWORD type = 0;
    DWORD size = 0;
    if (RegQueryValueExW(key, name, NULL, &type, NULL, &size) != ERROR_SUCCESS || size == 0) {
        RegCloseKey(key);
        return NULL;
    }
    wchar_t *buffer = (wchar_t *)xcalloc(1, size + sizeof(wchar_t));
    if (RegQueryValueExW(key, name, NULL, &type, (BYTE *)buffer, &size) != ERROR_SUCCESS) {
        free(buffer);
        RegCloseKey(key);
        return NULL;
    }
    RegCloseKey(key);
    if (type_out) *type_out = type;
    return buffer;
}

static int reg_set_string(
    HKEY root, const wchar_t *subkey, const wchar_t *name, const wchar_t *value, DWORD type
) {
    HKEY key;
    if (RegCreateKeyExW(root, subkey, 0, NULL, 0, KEY_WRITE, NULL, &key, NULL) != ERROR_SUCCESS) {
        return -1;
    }
    DWORD bytes = (DWORD)((wcslen(value) + 1) * sizeof(wchar_t));
    LONG rc = RegSetValueExW(key, name, 0, type, (const BYTE *)value, bytes);
    RegCloseKey(key);
    return rc == ERROR_SUCCESS ? 0 : -1;
}

static int reg_set_dword(HKEY root, const wchar_t *subkey, const wchar_t *name, DWORD value) {
    HKEY key;
    if (RegCreateKeyExW(root, subkey, 0, NULL, 0, KEY_WRITE, NULL, &key, NULL) != ERROR_SUCCESS) {
        return -1;
    }
    LONG rc = RegSetValueExW(key, name, 0, REG_DWORD, (const BYTE *)&value, sizeof(value));
    RegCloseKey(key);
    return rc == ERROR_SUCCESS ? 0 : -1;
}

static void reg_delete_tree(HKEY root, const wchar_t *subkey) {
    RegDeleteTreeW(root, subkey);
}

/* ---------- PATH（HKCU\Environment，无需管理员） ---------- */

static int same_directory(const wchar_t *left, size_t left_length, const wchar_t *right) {
    size_t right_length = wcslen(right);
    while (left_length > 0 && (left[left_length - 1] == L'\\' || left[left_length - 1] == L'/')) {
        --left_length;
    }
    while (right_length > 0 &&
           (right[right_length - 1] == L'\\' || right[right_length - 1] == L'/')) {
        --right_length;
    }
    return left_length == right_length &&
           _wcsnicmp(left, right, left_length) == 0;
}

static int path_contains(const wchar_t *path, const wchar_t *entry) {
    if (!path || !entry) return 0;
    const wchar_t *cursor = path;
    while (1) {
        const wchar_t *semicolon = wcschr(cursor, L';');
        size_t length = semicolon ? (size_t)(semicolon - cursor) : wcslen(cursor);
        if (same_directory(cursor, length, entry)) return 1;
        if (!semicolon) return 0;
        cursor = semicolon + 1;
    }
}

static wchar_t *path_without_entry(const wchar_t *path, const wchar_t *entry) {
    WBuf buffer;
    wb_init(&buffer);
    if (path) {
        const wchar_t *cursor = path;
        while (1) {
            const wchar_t *semicolon = wcschr(cursor, L';');
            size_t length = semicolon ? (size_t)(semicolon - cursor) : wcslen(cursor);
            if (length > 0 && !same_directory(cursor, length, entry)) {
                if (buffer.len) wb_add(&buffer, L";", 1);
                wb_add(&buffer, cursor, length);
            }
            if (!semicolon) break;
            cursor = semicolon + 1;
        }
    }
    return buffer.data;
}

static void broadcast_environment_change(void) {
    DWORD_PTR result = 0;
    SendMessageTimeoutW(
        HWND_BROADCAST, WM_SETTINGCHANGE, 0, (LPARAM)L"Environment",
        SMTO_ABORTIFHUNG, 2000, &result
    );
}

static int environment_add_path(const wchar_t *directory) {
    DWORD type = REG_EXPAND_SZ;
    wchar_t *current = reg_get_string(HKEY_CURRENT_USER, ENVIRONMENT_SUBKEY, L"Path", &type);
    if (current && path_contains(current, directory)) {
        /* 已经在 PATH 里：不重复添加，也不再声称自己拥有它。 */
        free(current);
        return 0;
    }
    WBuf buffer;
    wb_init(&buffer);
    if (current && *current) {
        wb_adds(&buffer, current);
        wb_add(&buffer, L";", 1);
    }
    wb_adds(&buffer, directory);
    DWORD write_type = type == REG_SZ ? REG_SZ : REG_EXPAND_SZ;
    int rc = reg_set_string(HKEY_CURRENT_USER, ENVIRONMENT_SUBKEY, L"Path", buffer.data, write_type);
    if (rc == 0) {
        reg_set_string(HKEY_CURRENT_USER, APP_SUBKEY, PATH_MARKER_NAME, directory, REG_SZ);
        broadcast_environment_change();
    }
    wb_free(&buffer);
    free(current);
    return rc;
}

static int environment_remove_path(const wchar_t *directory) {
    DWORD type = REG_EXPAND_SZ;
    wchar_t *current = reg_get_string(HKEY_CURRENT_USER, ENVIRONMENT_SUBKEY, L"Path", &type);
    if (!current) return 0;
    if (!path_contains(current, directory)) {
        free(current);
        return 0;
    }
    wchar_t *trimmed = path_without_entry(current, directory);
    DWORD write_type = type == REG_SZ ? REG_SZ : REG_EXPAND_SZ;
    int rc = reg_set_string(HKEY_CURRENT_USER, ENVIRONMENT_SUBKEY, L"Path", trimmed, write_type);
    if (rc == 0) broadcast_environment_change();
    free(trimmed);
    free(current);
    return rc;
}

/* ---------- 快捷方式 ---------- */

static int create_shortcut(
    const wchar_t *lnk_path, const wchar_t *target, const wchar_t *arguments,
    const wchar_t *workdir, const wchar_t *description
) {
    IShellLinkW *link = NULL;
    HRESULT hr = CoCreateInstance(
        &CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW, (void **)&link
    );
    if (FAILED(hr) || !link) return -1;
    IShellLinkW_SetPath(link, target);
    if (arguments) IShellLinkW_SetArguments(link, arguments);
    if (workdir) IShellLinkW_SetWorkingDirectory(link, workdir);
    if (description) IShellLinkW_SetDescription(link, description);
    IPersistFile *file = NULL;
    hr = IShellLinkW_QueryInterface(link, &IID_IPersistFile, (void **)&file);
    if (SUCCEEDED(hr) && file) {
        hr = IPersistFile_Save(file, lnk_path, TRUE);
        IPersistFile_Release(file);
    }
    IShellLinkW_Release(link);
    return SUCCEEDED(hr) ? 0 : -1;
}

static wchar_t *start_menu_programs(void) {
    wchar_t buffer[MAX_PATH];
    if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_PROGRAMS, NULL, 0, buffer))) {
        return wide_dup(buffer);
    }
    const wchar_t *appdata_env = _wgetenv(L"APPDATA");
    wchar_t *appdata = appdata_env ? wide_dup(appdata_env) : NULL;
    if (!appdata) return NULL;
    wchar_t *joined = wjoin(appdata, L"Microsoft\\Windows\\Start Menu\\Programs");
    free(appdata);
    return joined;
}

static wchar_t *start_menu_folder(void) {
    wchar_t *programs = start_menu_programs();
    if (!programs) return NULL;
    wchar_t *folder = wjoin(programs, L"Cosmic ASM");
    free(programs);
    return folder;
}

static int install_shortcuts(const wchar_t *install_dir, const wchar_t *setup_path) {
    wchar_t *folder = start_menu_folder();
    if (!folder) return -1;
    if (ensure_directory(folder) != 0) { free(folder); return -1; }
    wchar_t *target = wjoin(install_dir, L"cosmic.exe");
    wchar_t *lnk = wjoin(folder, L"Cosmic ASM.lnk");
    int rc = create_shortcut(lnk, target, NULL, install_dir, L"Cosmic ASM command line tool");
    free(lnk);
    free(target);
    if (rc == 0 && setup_path) {
        wchar_t *uninstall_lnk = wjoin(folder, L"Uninstall Cosmic ASM.lnk");
        rc = create_shortcut(
            uninstall_lnk, setup_path, L"/UNINSTALL", NULL, L"Remove Cosmic ASM"
        );
        free(uninstall_lnk);
    }
    free(folder);
    return rc;
}

static void remove_shortcuts(void) {
    wchar_t *folder = start_menu_folder();
    if (!folder) return;
    wchar_t *lnk = wjoin(folder, L"Cosmic ASM.lnk");
    DeleteFileW(lnk);
    free(lnk);
    wchar_t *uninstall_lnk = wjoin(folder, L"Uninstall Cosmic ASM.lnk");
    DeleteFileW(uninstall_lnk);
    free(uninstall_lnk);
    remove_directory_if_empty(folder);
    free(folder);
}

/* ---------- 交互 ---------- */

static int prompt_yes_no(const char *question, int default_yes) {
    printf("%s [%s]: ", question, default_yes ? "Y/n" : "y/N");
    fflush(stdout);
    char line[128];
    if (!fgets(line, sizeof(line), stdin)) return default_yes;
    char *text = str_trim(line);
    int answer = default_yes;
    if (text[0] == 'y' || text[0] == 'Y') answer = 1;
    else if (text[0] == 'n' || text[0] == 'N') answer = 0;
    free(text);
    return answer;
}

static wchar_t *prompt_path(const char *question, const wchar_t *default_value) {
    char *shown = narrow(default_value);
    printf("%s [%s]: ", question, shown);
    fflush(stdout);
    free(shown);
    char line[2048];
    if (!fgets(line, sizeof(line), stdin)) return wide_dup(default_value);
    char *text = str_trim(line);
    wchar_t *result = text[0] ? widen(text) : wide_dup(default_value);
    free(text);
    trim_backslash(result);
    return result;
}

static void show_license(void) {
    printf("\n----- %s %s - MIT License -----\n", APP_NAME, SETUP_VERSION);
    fwrite(payload_license, 1, payload_license_size, stdout);
    if (payload_license_size == 0 || payload_license[payload_license_size - 1] != '\n') {
        printf("\n");
    }
    printf("----- end of license -----\n\n");
}

static void print_usage(void) {
    printf(
        "%s %s installer\n"
        "\n"
        "  cosmic-setup.exe                        interactive install\n"
        "  cosmic-setup.exe /S /ACCEPT-LICENSE [/D=<dir>] [/NOPATH] [/NOSHORTCUT]\n"
        "                                         silent install\n"
        "  cosmic-setup.exe /S /UNINSTALL [/D=<dir>]\n"
        "                                         silent uninstall\n"
        "\n"
        "Options: /S silent, /ACCEPT-LICENSE accept the MIT license without prompting,\n"
        "         /D=<dir> install folder (default: %%ProgramFiles%%\\Cosmic ASM),\n"
        "         /NOPATH do not touch the user PATH, /NOSHORTCUT skip Start menu shortcuts,\n"
        "         /UNINSTALL remove the installed files and registry entries.\n",
        APP_NAME, SETUP_VERSION
    );
}

/* ---------- 安装 / 卸载 ---------- */

static int install_all(
    const wchar_t *install_dir, int add_path, int make_shortcuts,
    const wchar_t *setup_path, int silent
) {
    if (ensure_directory(install_dir) != 0) {
        fprintf(
            stderr,
            "cosmic-setup: cannot create '%s' (run as administrator for %%ProgramFiles%%, "
            "or pass /D=<writable dir>)\n",
            narrow(install_dir)
        );
        return 1;
    }
    for (size_t index = 0; index < PAYLOAD_COUNT; ++index) {
        wchar_t *target = wjoin(install_dir, widen(PAYLOAD[index].file_name));
        int rc = write_bytes(target, PAYLOAD[index].data, PAYLOAD[index].size);
        if (rc != 0) {
            fprintf(
                stderr, "cosmic-setup: cannot write '%s' (error %lu)\n",
                narrow(target), (unsigned long)GetLastError()
            );
            free(target);
            return 1;
        }
        if (!silent) {
            printf("  installed %-20s %8lu bytes\n", PAYLOAD[index].file_name,
                   (unsigned long)PAYLOAD[index].size);
        }
        free(target);
    }
    if (add_path) {
        if (environment_add_path(install_dir) == 0) {
            if (!silent) printf("  user PATH now contains %s\n", narrow(install_dir));
        } else if (!silent) {
            printf("  warning: could not update the user PATH\n");
        }
    }
    if (make_shortcuts) {
        if (install_shortcuts(install_dir, setup_path) == 0) {
            if (!silent) printf("  Start menu shortcuts created\n");
        } else if (!silent) {
            printf("  warning: could not create Start menu shortcuts\n");
        }
    }
    /* 卸载信息放在 HKCU，安静安装与临时目录测试都不需要管理员权限。 */
    wchar_t display_name[128];
    swprintf(display_name, 128, L"%s %s", L"Cosmic ASM", L"" SETUP_VERSION);
    reg_set_string(HKEY_CURRENT_USER, UNINSTALL_SUBKEY, L"DisplayName", display_name, REG_SZ);
    reg_set_string(HKEY_CURRENT_USER, UNINSTALL_SUBKEY, L"DisplayVersion", L"" SETUP_VERSION, REG_SZ);
    reg_set_string(HKEY_CURRENT_USER, UNINSTALL_SUBKEY, L"Publisher", widen(APP_PUBLISHER), REG_SZ);
    reg_set_string(HKEY_CURRENT_USER, UNINSTALL_SUBKEY, L"InstallLocation", install_dir, REG_SZ);
    wchar_t *icon = wjoin(install_dir, L"cosmic.exe");
    reg_set_string(HKEY_CURRENT_USER, UNINSTALL_SUBKEY, L"DisplayIcon", icon, REG_SZ);
    free(icon);
    if (setup_path) {
        WBuf command;
        wb_init(&command);
        wb_adds(&command, L"\"");
        wb_adds(&command, setup_path);
        wb_adds(&command, L"\" /UNINSTALL");
        reg_set_string(HKEY_CURRENT_USER, UNINSTALL_SUBKEY, L"UninstallString", command.data, REG_SZ);
        wb_free(&command);
    }
    reg_set_string(
        HKEY_CURRENT_USER, UNINSTALL_SUBKEY, L"Comments",
        L"MIT License, Copyright (c) 2026 Aya", REG_SZ
    );
    reg_set_string(
        HKEY_CURRENT_USER, UNINSTALL_SUBKEY, L"URLInfoAbout",
        L"https://github.com/HUOHONG-1234/Cosmic-ASM", REG_SZ
    );
    reg_set_dword(HKEY_CURRENT_USER, UNINSTALL_SUBKEY, L"NoModify", 1);
    reg_set_dword(HKEY_CURRENT_USER, UNINSTALL_SUBKEY, L"NoRepair", 1);
    return 0;
}

static int uninstall_all(const wchar_t *install_dir_override, int silent) {
    wchar_t *install_dir = install_dir_override
        ? wide_dup(install_dir_override)
        : reg_get_string(HKEY_CURRENT_USER, UNINSTALL_SUBKEY, L"InstallLocation", NULL);
    if (!install_dir) {
        fprintf(stderr, "cosmic-setup: Cosmic ASM is not installed for this user\n");
        return 1;
    }
    trim_backslash(install_dir);
    for (size_t index = 0; index < PAYLOAD_COUNT; ++index) {
        wchar_t *target = wjoin(install_dir, widen(PAYLOAD[index].file_name));
        if (DeleteFileW(target)) {
            if (!silent) printf("  removed %s\n", PAYLOAD[index].file_name);
        }
        free(target);
    }
    wchar_t *marker = reg_get_string(HKEY_CURRENT_USER, APP_SUBKEY, PATH_MARKER_NAME, NULL);
    environment_remove_path(marker ? marker : install_dir);
    free(marker);
    remove_shortcuts();
    reg_delete_tree(HKEY_CURRENT_USER, UNINSTALL_SUBKEY);
    reg_delete_tree(HKEY_CURRENT_USER, APP_SUBKEY);
    if (remove_directory_if_empty(install_dir) != 0) {
        fprintf(
            stderr,
            "cosmic-setup: '%s' still contains files that were not installed by Cosmic ASM\n",
            narrow(install_dir)
        );
    } else if (!silent) {
        printf("  removed %s\n", narrow(install_dir));
    }
    free(install_dir);
    return 0;
}

/* ---------- 入口 ---------- */

static const wchar_t *flag_body(const wchar_t *argument) {
    if (!argument || !argument[0]) return NULL;
    if (argument[0] == L'/' && argument[1]) return argument + 1;
    if (argument[0] == L'-' && argument[1]) {
        return argument[1] == L'-' && argument[2] ? argument + 2 : argument + 1;
    }
    return NULL;
}

static int flag_matches(const wchar_t *body, const wchar_t *first, const wchar_t *second) {
    if (!body) return 0;
    if (_wcsicmp(body, first) == 0) return 1;
    return second && _wcsicmp(body, second) == 0;
}

int main(void) {
    int argc = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) {
        fprintf(stderr, "cosmic-setup: cannot read the command line\n");
        return 2;
    }

    int silent = 0;
    int accept_license = 0;
    int no_path = 0;
    int no_shortcut = 0;
    int uninstall = 0;
    int help = 0;
    wchar_t *directory = NULL;

    for (int index = 1; index < argc; ++index) {
        const wchar_t *argument = argv[index];
        const wchar_t *body = flag_body(argument);
        if (flag_matches(body, L"S", L"silent")) { silent = 1; continue; }
        if (flag_matches(body, L"ACCEPT-LICENSE", L"accept-license")) { accept_license = 1; continue; }
        if (flag_matches(body, L"NOPATH", L"no-path")) { no_path = 1; continue; }
        if (flag_matches(body, L"NOSHORTCUT", L"no-shortcut")) { no_shortcut = 1; continue; }
        if (flag_matches(body, L"UNINSTALL", L"uninstall")) { uninstall = 1; continue; }
        if (flag_matches(body, L"HELP", L"help") || _wcsicmp(argument, L"-h") == 0 ||
            _wcsicmp(argument, L"/?") == 0) { help = 1; continue; }
        if (body && (_wcsnicmp(body, L"D=", 2) == 0 || _wcsnicmp(body, L"DIR=", 4) == 0)) {
            const wchar_t *value = body[1] == L'=' ? body + 2 : body + 4;
            free(directory);
            directory = wide_dup(value);
            trim_backslash(directory);
            continue;
        }
        if (flag_matches(body, L"D", L"dir") && index + 1 < argc) {
            free(directory);
            directory = wide_dup(argv[++index]);
            trim_backslash(directory);
            continue;
        }
        fprintf(stderr, "cosmic-setup: unknown option %s\n", narrow(argument));
        print_usage();
        LocalFree(argv);
        return 2;
    }

    if (help) {
        print_usage();
        LocalFree(argv);
        return 0;
    }

    wchar_t setup_buffer[MAX_PATH * 4];
    DWORD setup_length = GetModuleFileNameW(NULL, setup_buffer, (DWORD)(sizeof(setup_buffer) / sizeof(setup_buffer[0])));
    wchar_t *setup_path = setup_length ? wide_dup(setup_buffer) : NULL;

    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);

    int code = 0;
    if (uninstall) {
        code = uninstall_all(directory, silent);
        if (code == 0 && !silent) printf("Cosmic ASM removed.\n");
        goto done;
    }

    if (!silent) {
        printf("%s %s installer (native, MIT License)\n", APP_NAME, SETUP_VERSION);
        printf("Installs cosmic.exe, cosmicc.exe, cosmicvm.exe, cosp.exe and libcosmic_core.dll.\n");
        show_license();
        if (!accept_license && !prompt_yes_no("Do you accept the MIT License above?", 0)) {
            printf("License not accepted; nothing was installed.\n");
            code = 1;
            goto done;
        }
    } else if (!accept_license) {
        fprintf(stderr, "cosmic-setup: silent install needs /ACCEPT-LICENSE\n");
        code = 2;
        goto done;
    }

    wchar_t default_directory[1024];
    const wchar_t *program_files = _wgetenv(L"ProgramFiles");
    swprintf(default_directory, 1024, L"%s\\Cosmic ASM", program_files ? program_files : L"C:\\Program Files");

    wchar_t *install_dir;
    int add_path = !no_path;
    int make_shortcuts = !no_shortcut;
    if (silent) {
        install_dir = directory ? wide_dup(directory) : wide_dup(default_directory);
    } else {
        install_dir = directory ? wide_dup(directory)
                                : prompt_path("Install folder", default_directory);
        if (directory == NULL) {
            add_path = prompt_yes_no("Add the install folder to your user PATH?", 1);
            make_shortcuts = prompt_yes_no("Create Start menu shortcuts?", 1);
        }
    }
    trim_backslash(install_dir);

    printf("Installing %s %s to %s\n", APP_NAME, SETUP_VERSION, narrow(install_dir));
    code = install_all(install_dir, add_path, make_shortcuts, setup_path, silent);
    if (code == 0) {
        printf("Done. Open a new terminal and run: cosmic version\n");
    }
    free(install_dir);

done:
    CoUninitialize();
    free(setup_path);
    free(directory);
    LocalFree(argv);
    return code;
}
