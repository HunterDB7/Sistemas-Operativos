// Operaciones de disco: limpieza de cabeceras, particionado (MBR/GPT) y formateo (FAT32/NTFS)

#include "IsoInterno.hpp"

#include <algorithm>
#include <fcntl.h>
#include <linux/fs.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace iso_interno {

bool limpiarCabecerasDisco(const std::string& discoRuta, uint64_t tamDisco, std::string& errMsg) {
    int fd = open(discoRuta.c_str(), O_WRONLY | O_EXCL);
    if (fd < 0) {
        errMsg = errorSistema("No se pudo abrir la USB de forma exclusiva");
        return false;
    }

    std::vector<char> ceros(2 * 1024 * 1024, 0);
    if (!escribirTodo(fd, ceros.data(), ceros.size())) {
        errMsg = errorSistema("Error limpiando el inicio de la USB");
        close(fd);
        return false;
    }

    if (tamDisco > 4ULL * 1024ULL * 1024ULL) {
        off_t offsetFinal = static_cast<off_t>(tamDisco - (1024ULL * 1024ULL));
        if (pwrite(fd, ceros.data(), 1024ULL * 1024ULL, offsetFinal) < 0) {
            errMsg = errorSistema("Error limpiando el final de la USB");
            close(fd);
            return false;
        }
    }

    fsync(fd);
    close(fd);
    return true;
}

bool crearTablaParticiones(const Config& c, Progreso& p, std::string& errMsg) {
    std::string script;
    if (c.particion == PART_MBR) {
        script = "label: dos\n";
        script += (c.fs == FS_FAT32)
            ? "start=2048, type=c, bootable\n"
            : "start=2048, type=7, bootable\n";
    } else {
        script = "label: gpt\n";
        script += (c.destino == DEST_UEFI && c.fs == FS_FAT32)
            ? "start=2048, type=C12A7328-F81F-11D2-BA4B-00A0C93EC93B\n"  // EFI System Partition
            : "start=2048, type=EBD0A0A2-B9E5-4433-87C0-68B6B72699C7\n"; // Basic Data
    }

    std::string salida;
    int rc = ejecutarComando({"sfdisk", "--wipe", "always", "--wipe-partitions", "always", c.disp.ruta},
                             script, salida, p);
    if (rc == -2) {
        errMsg = "Cancelado durante el particionado: la USB quedo incompleta";
        return false;
    }
    if (rc != 0) {
        errMsg = "Error creando tabla de particiones (sfdisk): " + recortarTexto(salida);
        return false;
    }

    int fd = open(c.disp.ruta.c_str(), O_RDONLY);
    if (fd >= 0) {
        ioctl(fd, BLKRRPART, 0);
        close(fd);
    }

    if (!buscarBinario("udevadm").empty()) {
        std::string dummy;
        ejecutarComando({"udevadm", "settle", "--timeout=5"}, "", dummy, p);
    }

    std::string part = rutaParticion(c.disp.ruta, 1);
    struct stat st {};
    for (int intento = 0; intento < 50; intento++) {
        if (p.cancelar) {
            errMsg = "Cancelado esperando la particion: la USB quedo incompleta";
            return false;
        }
        if (stat(part.c_str(), &st) == 0 && S_ISBLK(st.st_mode)) return true;
        usleep(100000);
    }

    errMsg = "El kernel no detecto la nueva particion " + part;
    return false;
}

static bool borradoCompletoParticion(const std::string& partRuta, Progreso& p, std::string& errMsg) {
    int fd = open(partRuta.c_str(), O_WRONLY | O_EXCL);
    if (fd < 0) {
        errMsg = errorSistema("No se pudo abrir la particion para formato completo");
        return false;
    }

    uint64_t tamPart = 0;
    if (ioctl(fd, BLKGETSIZE64, &tamPart) != 0 || tamPart == 0) {
        errMsg = errorSistema("No se pudo obtener el tamano de la particion");
        close(fd);
        return false;
    }

    std::vector<char> ceros(BLOQUE_BORRADO, 0);
    uint64_t escritos = 0;
    while (escritos < tamPart) {
        if (p.cancelar) {
            fsync(fd);
            close(fd);
            errMsg = "Cancelado durante el formato completo: la USB quedo incompleta";
            return false;
        }
        size_t aEscribir = static_cast<size_t>(std::min<uint64_t>(BLOQUE_BORRADO, tamPart - escritos));
        if (!escribirTodo(fd, ceros.data(), aEscribir)) {
            errMsg = errorSistema("Error escribiendo ceros en formato completo");
            close(fd);
            return false;
        }
        escritos += aEscribir;
        int pct = 12 + static_cast<int>((escritos * 13ULL) / tamPart);
        ponerEtapa(p, "Formato completo (limpiando sectores)", pct);
    }

    if (fsync(fd) != 0) {
        errMsg = errorSistema("Error sincronizando formato completo");
        close(fd);
        return false;
    }
    close(fd);
    return true;
}

bool formatearParticion(const Config& c, const std::string& partRuta,
                        Progreso& p, std::string& errMsg) {
    if (!c.rapido) {
        ponerEtapa(p, "Formato completo (limpiando sectores)", 12);
        if (!borradoCompletoParticion(partRuta, p, errMsg)) return false;
    }

    ponerEtapa(p, c.fs == FS_FAT32 ? "Formateando en FAT32" : "Formateando en NTFS", 25);

    std::vector<std::string> cmd;
    if (c.fs == FS_FAT32) {
        cmd = {"mkfs.vfat", "-F", "32", "-n", c.etiqueta};
        if (c.unidad > 0) {
            int tamSector = 512;
            int fd = open(partRuta.c_str(), O_RDONLY);
            if (fd >= 0) {
                int s = 0;
                if (ioctl(fd, BLKSSZGET, &s) == 0 && s > 0) tamSector = s;
                close(fd);
            }
            int spc = std::max(1, c.unidad / tamSector);
            cmd.push_back("-s");
            cmd.push_back(std::to_string(spc));
        }
        cmd.push_back(partRuta);
    } else {
        cmd = {"mkfs.ntfs", "-Q", "-L", c.etiqueta};
        if (c.unidad > 0) {
            cmd.push_back("-c");
            cmd.push_back(std::to_string(c.unidad));
        }
        cmd.push_back(partRuta);
    }

    std::string salida;
    int rc = ejecutarComando(cmd, "", salida, p);
    if (rc == -2) {
        errMsg = "Cancelado durante el formateo: la USB quedo incompleta";
        return false;
    }
    if (rc != 0) {
        errMsg = "Error formateando la particion: " + recortarTexto(salida);
        return false;
    }
    return true;
}

} // namespace iso_interno
