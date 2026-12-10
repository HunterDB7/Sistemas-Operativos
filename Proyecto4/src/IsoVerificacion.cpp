// Copia de archivos con calculo de hash y verificacion de particiones, formato e integridad

#include "IsoInterno.hpp"

#include <cstring>
#include <fcntl.h>
#include <linux/fs.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

namespace iso_interno {

bool copiarArchivoUnico(const fs::path& origen, const fs::path& destino,
                        uint64_t& copiadosGlobales, uint64_t totalGlobal,
                        uint64_t& hashOut, uint64_t& tamanoOut,
                        Progreso& p, std::string& errMsg) {
    int fdSrc = open(origen.c_str(), O_RDONLY);
    if (fdSrc < 0) {
        errMsg = errorSistema("No se pudo abrir archivo de la ISO (" + origen.filename().string() + ")");
        return false;
    }

    int fdDst = open(destino.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fdDst < 0) {
        errMsg = errorSistema("No se pudo crear archivo en la USB (" + destino.filename().string() + ")");
        close(fdSrc);
        return false;
    }

    std::vector<unsigned char> buf(BLOQUE_COPIA);
    uint64_t hash = 14695981039346656037ULL;
    uint64_t totalArchivo = 0;

    while (true) {
        if (p.cancelar) {
            close(fdSrc);
            close(fdDst);
            errMsg = "Cancelado durante la copia: la USB quedo incompleta y no va a arrancar";
            return false;
        }
        ssize_t n = leerBloque(fdSrc, buf.data(), buf.size());
        if (n < 0) {
            errMsg = errorSistema("Error leyendo la ISO (" + origen.filename().string() + ")");
            close(fdSrc);
            close(fdDst);
            return false;
        }
        if (n == 0) break;

        if (!escribirTodo(fdDst, buf.data(), static_cast<size_t>(n))) {
            errMsg = errorSistema("Error escribiendo en la USB (" + destino.filename().string() + ")");
            close(fdSrc);
            close(fdDst);
            return false;
        }

        hash = fnv1aActualizar(hash, buf.data(), static_cast<size_t>(n));
        totalArchivo += static_cast<uint64_t>(n);
        copiadosGlobales += static_cast<uint64_t>(n);

        if (totalGlobal > 0) {
            int pct = 30 + static_cast<int>((copiadosGlobales * 45ULL) / totalGlobal);
            if (pct > 75) pct = 75;
            ponerEtapa(p, "Copiando archivos de la ISO", pct);
        }
    }

    close(fdSrc);
    if (close(fdDst) != 0) {
        errMsg = errorSistema("Error cerrando archivo escrito en la USB");
        return false;
    }

    hashOut = hash;
    tamanoOut = totalArchivo;
    return true;
}

bool copiarArbolSimple(const fs::path& origenDir, const fs::path& destinoDir,
                       Progreso& p, std::string& errMsg) {
    std::error_code ec;
    for (const auto& entry : fs::recursive_directory_iterator(origenDir, fs::directory_options::skip_permission_denied, ec)) {
        if (p.cancelar) {
            errMsg = "Cancelado copiando archivos de arranque: la USB quedo incompleta";
            return false;
        }
        fs::path rel = fs::relative(entry.path(), origenDir, ec);
        if (ec) continue;
        fs::path dst = destinoDir / rel;

        if (entry.is_directory(ec)) {
            fs::create_directories(dst, ec);
        } else if (entry.is_regular_file(ec)) {
            fs::create_directories(dst.parent_path(), ec);
            uint64_t dummyCop = 0, dummyHash = 0, dummyTam = 0;
            if (!copiarArchivoUnico(entry.path(), dst, dummyCop, 0, dummyHash, dummyTam, p, errMsg)) {
                return false;
            }
        }
    }
    return true;
}

void vaciarCacheBloque(const std::string& rutaDev) {
    int fd = open(rutaDev.c_str(), O_RDONLY);
    if (fd >= 0) {
        ioctl(fd, BLKFLSBUF, 0);
        close(fd);
    }
}

bool verificarEstructuraDisco(const Config& c, const std::string& partRuta, std::string& errMsg) {
    int fd = open(c.disp.ruta.c_str(), O_RDONLY);
    if (fd < 0) {
        errMsg = errorSistema("No se pudo abrir la USB para verificar particiones");
        return false;
    }
    unsigned char sectores[1024] = {0};
    ssize_t n = leerBloque(fd, sectores, sizeof(sectores));
    close(fd);

    if (n < 1024 || sectores[510] != 0x55 || sectores[511] != 0xAA) {
        errMsg = "Verificacion fallida: firma MBR (55 AA) ausente en la USB";
        return false;
    }

    if (c.particion == PART_GPT) {
        if (std::memcmp(sectores + 512, "EFI PART", 8) != 0) {
            errMsg = "Verificacion fallida: encabezado GPT ('EFI PART') ausente";
            return false;
        }
    } else {
        uint8_t tipoPart = sectores[446 + 4];
        uint32_t numSec  = le32(sectores + 446 + 12);
        uint8_t esperado = (c.fs == FS_FAT32) ? 0x0C : 0x07;
        if (tipoPart != esperado || numSec == 0) {
            errMsg = "Verificacion fallida: la tabla MBR no coincide con la particion creada";
            return false;
        }
        if (c.destino == DEST_BIOS) {
            if (sectores[446] != 0x80) {
                errMsg = "Verificacion fallida: la particion MBR no tiene bandera activa de arranque";
                return false;
            }
            bool tieneCodigo = false;
            for (int i = 0; i < 440; i++) {
                if (sectores[i] != 0) { tieneCodigo = true; break; }
            }
            if (!tieneCodigo) {
                errMsg = "Verificacion fallida: el sector MBR no contiene codigo de arranque BIOS";
                return false;
            }
        }
    }

    int fdPart = open(partRuta.c_str(), O_RDONLY);
    if (fdPart < 0) {
        errMsg = errorSistema("No se pudo abrir la particion para verificar el formato");
        return false;
    }
    unsigned char vbr[512] = {0};
    n = leerBloque(fdPart, vbr, sizeof(vbr));
    close(fdPart);

    if (n < 512) {
        errMsg = "Verificacion fallida: no se pudo leer el sector de arranque de la particion";
        return false;
    }
    if (c.fs == FS_FAT32) {
        if (vbr[510] != 0x55 || vbr[511] != 0xAA || std::memcmp(vbr + 82, "FAT32   ", 8) != 0) {
            errMsg = "Verificacion fallida: la particion no contiene un formato FAT32 valido";
            return false;
        }
    } else if (std::memcmp(vbr + 3, "NTFS    ", 8) != 0) {
        errMsg = "Verificacion fallida: la particion no contiene un formato NTFS valido";
        return false;
    }

    return true;
}

bool verificarArchivosCopiados(const Config& c, const fs::path& dirUsb,
                               const std::vector<ArchivoCopiado>& archivos,
                               uint64_t totalBytes, Progreso& p, std::string& errMsg) {
    if (c.destino == DEST_UEFI) {
        bool okEfi = !buscarInsensible(dirUsb, {"EFI", "BOOT", "BOOTX64.EFI"}).empty() ||
                     !buscarInsensible(dirUsb, {"EFI", "BOOT", "BOOTIA32.EFI"}).empty() ||
                     !buscarInsensible(dirUsb, {"EFI", "BOOT", "BOOTAA64.EFI"}).empty();
        if (!okEfi) {
            errMsg = "Verificacion fallida: falta el binario EFI/BOOT/BOOTX64.EFI en la USB";
            return false;
        }
    }

    std::vector<unsigned char> buf(BLOQUE_COPIA);
    uint64_t verificados = 0;

    for (const ArchivoCopiado& reg : archivos) {
        if (p.cancelar) {
            errMsg = "Verificacion cancelada: la USB se preparo pero NO se termino de verificar";
            return false;
        }

        fs::path rutaDst = dirUsb / reg.rutaRelativa;
        int fd = open(rutaDst.c_str(), O_RDONLY);
        if (fd < 0) {
            errMsg = "Verificacion fallida: falta el archivo '" + reg.rutaRelativa + "' en la USB";
            return false;
        }

        uint64_t hash = 14695981039346656037ULL;
        uint64_t tamLeido = 0;
        while (true) {
            if (p.cancelar) {
                close(fd);
                errMsg = "Verificacion cancelada: la USB se preparo pero NO se termino de verificar";
                return false;
            }
            ssize_t n = leerBloque(fd, buf.data(), buf.size());
            if (n < 0) {
                errMsg = errorSistema("Error leyendo la USB al verificar '" + reg.rutaRelativa + "'");
                close(fd);
                return false;
            }
            if (n == 0) break;

            hash = fnv1aActualizar(hash, buf.data(), static_cast<size_t>(n));
            tamLeido += static_cast<uint64_t>(n);
            verificados += static_cast<uint64_t>(n);

            if (totalBytes > 0) {
                int pct = 86 + static_cast<int>((verificados * 14ULL) / totalBytes);
                if (pct > 100) pct = 100;
                ponerEtapa(p, "Verificando archivos en la USB", pct);
            }
        }
        close(fd);

        if (tamLeido != reg.tamano || hash != reg.hash) {
            errMsg = "Verificacion fallida: archivo corrupto o incompleto (" + reg.rutaRelativa + ")";
            return false;
        }
    }

    return true;
}

} // namespace iso_interno
