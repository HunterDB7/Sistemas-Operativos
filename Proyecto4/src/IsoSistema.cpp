// Utilidades de sistema: ejecucion controlada de comandos, E/S, hash y montajes

#include "IsoInterno.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <signal.h>
#include <sys/mount.h>
#include <sys/wait.h>
#include <unistd.h>

namespace fs = std::filesystem;

namespace iso_interno {

void RecursosTemporales::desmontarUsb() {
    if (usbMontada && !dirUsb.empty()) {
        sync();
        if (umount2(dirUsb.c_str(), 0) != 0) {
            umount2(dirUsb.c_str(), MNT_DETACH);
        }
        usbMontada = false;
    }
}

void RecursosTemporales::desmontarIso() {
    if (isoMontada && !dirIso.empty()) {
        if (umount2(dirIso.c_str(), 0) != 0) {
            umount2(dirIso.c_str(), MNT_DETACH);
        }
        isoMontada = false;
    }
}

RecursosTemporales::~RecursosTemporales() {
    desmontarUsb();
    desmontarIso();
    if (!dirUsb.empty()) rmdir(dirUsb.c_str());
    if (!dirIso.empty()) rmdir(dirIso.c_str());
}

std::string errorSistema(const std::string& que, int err) {
    if (err == EACCES || err == EPERM) return que + ": sin permisos (ejecuta con sudo)";
    if (err == EBUSY) return que + ": el dispositivo esta en uso";
    if (err == ENOSPC) return que + ": no hay espacio suficiente en la USB";
    if (err == EFBIG) return que + ": archivo supera el limite del sistema de archivos";
    if (err == EIO || err == ENODEV || err == ENXIO || err == ENOENT) {
        return que + ": fallo de entrada/salida, revisa si la USB se desconecto";
    }
    return que + ": " + std::strerror(err);
}

std::string recortarTexto(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) {
        s.pop_back();
    }
    return s;
}

std::string aMinusculas(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return s;
}

uint16_t le16(const unsigned char* p) {
    return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t le32(const unsigned char* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t fnv1aActualizar(uint64_t hash, const unsigned char* datos, size_t n) {
    for (size_t i = 0; i < n; i++) {
        hash ^= datos[i];
        hash *= 1099511628211ULL;
    }
    return hash;
}

std::string rutaParticion(const std::string& disco, int num) {
    if (!disco.empty() && std::isdigit(static_cast<unsigned char>(disco.back()))) {
        return disco + "p" + std::to_string(num);
    }
    return disco + std::to_string(num);
}

bool escribirTodo(int fd, const void* buf, size_t n) {
    const char* ptr = static_cast<const char*>(buf);
    size_t total = 0;
    while (total < n) {
        ssize_t w = write(fd, ptr + total, n - total);
        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (w == 0) return false;
        total += static_cast<size_t>(w);
    }
    return true;
}

ssize_t leerBloque(int fd, void* buf, size_t n) {
    char* ptr = static_cast<char*>(buf);
    size_t total = 0;
    while (total < n) {
        ssize_t r = read(fd, ptr + total, n - total);
        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (r == 0) break;
        total += static_cast<size_t>(r);
    }
    return static_cast<ssize_t>(total);
}

std::string buscarBinario(const std::string& nombre) {
    if (nombre.find('/') != std::string::npos) {
        return access(nombre.c_str(), X_OK) == 0 ? nombre : "";
    }
    std::vector<std::string> rutas = {"/usr/sbin", "/sbin", "/usr/bin", "/bin"};
    if (const char* envPath = std::getenv("PATH")) {
        std::string p(envPath);
        size_t pos = 0;
        while (pos <= p.size()) {
            size_t sep = p.find(':', pos);
            std::string dir = (sep == std::string::npos) ? p.substr(pos) : p.substr(pos, sep - pos);
            if (!dir.empty()) rutas.push_back(dir);
            if (sep == std::string::npos) break;
            pos = sep + 1;
        }
    }
    for (const std::string& dir : rutas) {
        std::string candidato = dir + "/" + nombre;
        if (access(candidato.c_str(), X_OK) == 0) return candidato;
    }
    return "";
}

int ejecutarComando(const std::vector<std::string>& args,
                    const std::string& entradaStdin,
                    std::string& salida,
                    Progreso& p) {
    salida.clear();
    if (args.empty()) return -1;

    std::string bin = buscarBinario(args[0]);
    if (bin.empty()) {
        salida = "No se encontro el programa '" + args[0] + "'";
        return -1;
    }

    int pipeIn[2]  = {-1, -1};
    int pipeOut[2] = {-1, -1};
    if (pipe(pipeOut) != 0) return -1;
    if (!entradaStdin.empty() && pipe(pipeIn) != 0) {
        close(pipeOut[0]);
        close(pipeOut[1]);
        return -1;
    }

    pid_t pid = fork();
    if (pid < 0) {
        close(pipeOut[0]);
        close(pipeOut[1]);
        if (pipeIn[0] >= 0) { close(pipeIn[0]); close(pipeIn[1]); }
        return -1;
    }

    if (pid == 0) {
        if (!entradaStdin.empty()) {
            dup2(pipeIn[0], STDIN_FILENO);
            close(pipeIn[0]);
            close(pipeIn[1]);
        } else {
            int devNull = open("/dev/null", O_RDONLY);
            if (devNull >= 0) {
                dup2(devNull, STDIN_FILENO);
                close(devNull);
            }
        }
        dup2(pipeOut[1], STDOUT_FILENO);
        dup2(pipeOut[1], STDERR_FILENO);
        close(pipeOut[0]);
        close(pipeOut[1]);

        std::vector<char*> argv;
        argv.reserve(args.size() + 1);
        argv.push_back(const_cast<char*>(bin.c_str()));
        for (size_t i = 1; i < args.size(); i++) {
            argv.push_back(const_cast<char*>(args[i].c_str()));
        }
        argv.push_back(nullptr);

        execv(bin.c_str(), argv.data());
        _exit(127);
    }

    close(pipeOut[1]);
    if (!entradaStdin.empty()) {
        close(pipeIn[0]);
        escribirTodo(pipeIn[1], entradaStdin.data(), entradaStdin.size());
        close(pipeIn[1]);
    }

    int flags = fcntl(pipeOut[0], F_GETFL, 0);
    if (flags >= 0) fcntl(pipeOut[0], F_SETFL, flags | O_NONBLOCK);

    char buf[512];
    int status = 0;
    bool cancelado = false;

    while (true) {
        ssize_t r;
        while ((r = read(pipeOut[0], buf, sizeof(buf))) > 0) {
            if (salida.size() < 4096) salida.append(buf, static_cast<size_t>(r));
        }

        pid_t res = waitpid(pid, &status, WNOHANG);
        if (res == pid) break;
        if (res < 0) {
            if (errno == EINTR) continue;
            break;
        }

        if (p.cancelar) {
            cancelado = true;
            kill(pid, SIGTERM);
            for (int i = 0; i < 10; i++) {
                usleep(50000);
                if (waitpid(pid, &status, WNOHANG) == pid) goto fin_espera;
            }
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
            break;
        }
        usleep(50000);
    }

fin_espera:
    ssize_t r;
    while ((r = read(pipeOut[0], buf, sizeof(buf))) > 0) {
        if (salida.size() < 4096) salida.append(buf, static_cast<size_t>(r));
    }
    close(pipeOut[0]);

    if (cancelado) return -2;
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return -1;
}

std::string crearDirTemporal(const char* prefijo) {
    std::string tmpl = std::string("/tmp/") + prefijo + "XXXXXX";
    std::vector<char> buf(tmpl.begin(), tmpl.end());
    buf.push_back('\0');
    char* res = mkdtemp(buf.data());
    return res ? std::string(res) : "";
}

fs::path buscarInsensible(const fs::path& base, const std::vector<std::string>& partes) {
    fs::path actual = base;
    for (const std::string& objetivo : partes) {
        std::string objMin = aMinusculas(objetivo);
        bool encontrado = false;
        std::error_code ec;
        for (const auto& entry : fs::directory_iterator(actual, ec)) {
            if (aMinusculas(entry.path().filename().string()) == objMin) {
                actual = entry.path();
                encontrado = true;
                break;
            }
        }
        if (!encontrado) return {};
    }
    return actual;
}

bool montarParticionUsb(const std::string& partRuta, const std::string& dirUsb,
                        SistemaArchivos fsTipo, bool soloLectura,
                        std::string& detalleError, Progreso& p) {
    std::string opts = soloLectura ? "ro" : "rw";
    if (fsTipo == FS_FAT32) {
        return ejecutarComando({"mount", "-t", "vfat", "-o", opts + ",utf8", partRuta, dirUsb},
                               "", detalleError, p) == 0;
    }

    if (ejecutarComando({"mount", "-t", "ntfs3", "-o", opts, partRuta, dirUsb},
                        "", detalleError, p) == 0) {
        return true;
    }
    if (ejecutarComando({"mount", "-t", "ntfs-3g", "-o", opts, partRuta, dirUsb},
                        "", detalleError, p) == 0) {
        return true;
    }
    return ejecutarComando({"mount", "-o", opts, partRuta, dirUsb}, "", detalleError, p) == 0;
}

} // namespace iso_interno
