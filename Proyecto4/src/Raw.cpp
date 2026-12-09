// Escritura en bruto: copia la imagen byte por byte a la USB y luego la verifica

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <linux/fs.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "Config.hpp"

const long long BLOQUE = 4 * 1024 * 1024;   // se copia de 4 MB en 4 MB

// Lee hasta n bytes (menos si se acaba el archivo). Devuelve -1 si hay error
static long long leerTodo(int fd, char* buf, long long n) {
    long long total = 0;
    while (total < n) {
        ssize_t r = read(fd, buf + total, n - total);
        if (r < 0) return -1;
        if (r == 0) break;
        total += r;
    }
    return total;
}

static bool escribirTodo(int fd, const char* buf, long long n) {
    long long total = 0;
    while (total < n) {
        ssize_t r = write(fd, buf + total, n - total);
        if (r <= 0) return false;
        total += r;
    }
    return true;
}

// Mensaje entendible segun el error del sistema
static std::string errorSistema(const std::string& que) {
    if (errno == EACCES || errno == EPERM) return que + ": sin permisos (ejecuta con sudo)";
    if (errno == EBUSY) return que + ": el dispositivo esta en uso";
    if (errno == ENOSPC) return que + ": no hay espacio en la USB";
    if (errno == EIO || errno == ENODEV || errno == ENXIO || errno == ENOENT) {
        return que + ": fallo de entrada/salida, revisa si la USB se desconecto";
    }
    return que + ": " + strerror(errno);
}

// Cierra los archivos y termina con error
static bool fallar(Progreso& p, const std::string& mensaje, int fd1, int fd2) {
    if (fd1 >= 0) close(fd1);
    if (fd2 >= 0) close(fd2);
    terminar(p, false, mensaje);
    return false;
}

// Compara la imagen con lo que quedo escrito en la USB
static bool verificar(const Config& c, Progreso& p) {
    int img = open(c.img.ruta.c_str(), O_RDONLY);
    if (img < 0) return fallar(p, errorSistema("No se pudo abrir la imagen"), -1, -1);
    int usb = open(c.disp.ruta.c_str(), O_RDONLY);
    if (usb < 0) return fallar(p, errorSistema("No se pudo abrir la USB"), img, -1);

    // Vaciar la cache para leer de verdad desde la USB y no desde memoria
    ioctl(usb, BLKFLSBUF, 0);

    std::vector<char> a(BLOQUE), b(BLOQUE);
    long long total = c.img.tamano;
    long long hechos = 0;

    while (hechos < total) {
        if (p.cancelar) {
            return fallar(p, "Verificacion cancelada: la imagen se escribio pero NO se verifico", img, usb);
        }
        long long n = leerTodo(img, a.data(), BLOQUE);
        if (n <= 0) return fallar(p, errorSistema("Error leyendo la imagen"), img, usb);
        long long m = leerTodo(usb, b.data(), n);
        if (m != n) return fallar(p, errorSistema("Error leyendo la USB"), img, usb);

        if (memcmp(a.data(), b.data(), n) != 0) {
            return fallar(p, "Error de verificacion: los datos de la USB no coinciden con la imagen", img, usb);
        }
        hechos += n;
        ponerEtapa(p, "Verificando datos escritos", hechos * 100 / total);
    }

    close(img);
    close(usb);
    terminar(p, true, "Listo: la imagen se escribio y se verifico correctamente");
    return true;
}

bool escribirRaw(const Config& c, Progreso& p) {
    ponerEtapa(p, "Comprobando dispositivo", 0);
    if (!verificarDispositivo(c.disp)) {
        return fallar(p, "La USB cambio o se desconecto. No se escribio nada", -1, -1);
    }

    ponerEtapa(p, "Desmontando particiones", 0);
    if (!desmontarDispositivo(c.disp)) {
        return fallar(p, "No se pudieron desmontar las particiones de la USB", -1, -1);
    }

    int img = open(c.img.ruta.c_str(), O_RDONLY);
    if (img < 0) return fallar(p, errorSistema("No se pudo abrir la imagen"), -1, -1);

    // O_EXCL en un disco hace que falle si alguien mas lo esta usando
    int usb = open(c.disp.ruta.c_str(), O_WRONLY | O_EXCL);
    if (usb < 0) return fallar(p, errorSistema("No se pudo abrir la USB"), img, -1);

    std::vector<char> buf(BLOQUE);
    long long total = c.img.tamano;
    long long hechos = 0;

    while (hechos < total) {
        if (p.cancelar) {
            fsync(usb);
            return fallar(p, "Cancelado: la USB quedo incompleta y no va a arrancar", img, usb);
        }
        long long n = leerTodo(img, buf.data(), BLOQUE);
        if (n <= 0) {
            return fallar(p, errorSistema("Error leyendo la imagen") + ". La USB quedo incompleta", img, usb);
        }
        if (!escribirTodo(usb, buf.data(), n)) {
            return fallar(p, errorSistema("Error escribiendo en la USB") + ". La USB quedo incompleta", img, usb);
        }
        hechos += n;
        ponerEtapa(p, "Escribiendo imagen", hechos * 100 / total);
    }

    // Esperar a que todo llegue fisicamente a la USB
    ponerEtapa(p, "Sincronizando escrituras pendientes", 100);
    if (fsync(usb) != 0) {
        return fallar(p, errorSistema("Error al sincronizar la USB"), img, usb);
    }
    close(img);
    close(usb);

    ponerEtapa(p, "Verificando datos escritos", 0);
    return verificar(c, p);
}
