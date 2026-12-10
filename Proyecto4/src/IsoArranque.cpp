// Configuracion de arranque UEFI (EFI/BOOT + El Torito) y BIOS (GRUB2, SYSLINUX, bootmgr)

#include "IsoInterno.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <sys/mount.h>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

namespace iso_interno {

static bool extraerEfiDeElTorito(const std::string& rutaIso, const fs::path& dirUsb,
                                 Progreso& p, std::string& errMsg) {
    std::ifstream iso(rutaIso, std::ios::binary);
    if (!iso) return false;

    unsigned char sec[2048] = {0};
    iso.seekg(17LL * 2048LL);
    iso.read(reinterpret_cast<char*>(sec), 2048);
    if (iso.gcount() < 2048 || std::memcmp(sec + 7, "EL TORITO SPECIFICATION", 23) != 0) {
        return false;
    }

    uint32_t catalogo = le32(sec + 0x47);
    iso.seekg(static_cast<std::streamoff>(catalogo) * 2048LL);
    iso.read(reinterpret_cast<char*>(sec), 2048);
    if (iso.gcount() < 64) return false;

    uint32_t efiLba = 0;
    if (sec[1] == 0xEF && sec[32] == 0x88) {
        efiLba = le32(sec + 32 + 8);
    } else {
        for (int i = 64; i <= 2048 - 64; i += 32) {
            if ((sec[i] == 0x90 || sec[i] == 0x91) && sec[i + 1] == 0xEF && sec[i + 32] == 0x88) {
                efiLba = le32(sec + i + 32 + 8);
                break;
            }
        }
    }
    if (efiLba == 0) return false;

    unsigned char bpb[512] = {0};
    iso.seekg(static_cast<std::streamoff>(efiLba) * 2048LL);
    iso.read(reinterpret_cast<char*>(bpb), 512);
    if (iso.gcount() < 512) return false;

    uint16_t bytesPorSector = le16(bpb + 11);
    if (bytesPorSector != 512 && bytesPorSector != 1024 &&
        bytesPorSector != 2048 && bytesPorSector != 4096) {
        return false;
    }
    uint32_t totalSectores = le16(bpb + 19);
    if (totalSectores == 0) totalSectores = le32(bpb + 32);
    uint64_t tamImg = static_cast<uint64_t>(totalSectores) * bytesPorSector;
    if (tamImg < 65536ULL || tamImg > 256ULL * 1024ULL * 1024ULL) return false;

    char tmplImg[] = "/tmp/usb_efi_XXXXXX";
    int fdTmp = mkstemp(tmplImg);
    if (fdTmp < 0) return false;
    std::string rutaTmpImg(tmplImg);

    iso.seekg(static_cast<std::streamoff>(efiLba) * 2048LL);
    std::vector<char> buf(65536);
    uint64_t restantes = tamImg;
    bool okCopia = true;
    while (restantes > 0) {
        size_t bloque = static_cast<size_t>(std::min<uint64_t>(buf.size(), restantes));
        iso.read(buf.data(), static_cast<std::streamsize>(bloque));
        std::streamsize leidos = iso.gcount();
        if (leidos <= 0 || !escribirTodo(fdTmp, buf.data(), static_cast<size_t>(leidos))) {
            okCopia = false;
            break;
        }
        restantes -= static_cast<uint64_t>(leidos);
    }
    close(fdTmp);

    if (!okCopia) {
        unlink(rutaTmpImg.c_str());
        return false;
    }

    std::string dirEfi = crearDirTemporal("usb_efimnt_");
    bool ok = false;
    if (!dirEfi.empty()) {
        std::string salida;
        if (ejecutarComando({"mount", "-o", "ro,loop", rutaTmpImg, dirEfi}, "", salida, p) == 0) {
            ok = copiarArbolSimple(dirEfi, dirUsb, p, errMsg);
            if (umount2(dirEfi.c_str(), 0) != 0) umount2(dirEfi.c_str(), MNT_DETACH);
        }
        rmdir(dirEfi.c_str());
    }
    unlink(rutaTmpImg.c_str());
    return ok;
}

bool configurarArranqueUefi(const Config& c, const fs::path& dirUsb,
                            Progreso& p, std::string& errMsg) {
    ponerEtapa(p, "Configurando estructura de arranque UEFI", 76);

    auto tieneBinarioEfi = [&]() -> bool {
        return !buscarInsensible(dirUsb, {"EFI", "BOOT", "BOOTX64.EFI"}).empty() ||
               !buscarInsensible(dirUsb, {"EFI", "BOOT", "BOOTIA32.EFI"}).empty() ||
               !buscarInsensible(dirUsb, {"EFI", "BOOT", "BOOTAA64.EFI"}).empty();
    };

    if (tieneBinarioEfi()) return true;
    if (extraerEfiDeElTorito(c.img.ruta, dirUsb, p, errMsg) && tieneBinarioEfi()) return true;

    const std::vector<std::vector<std::string>> candidatosImg = {
        {"boot", "grub", "efi.img"},
        {"images", "efiboot.img"},
        {"isolinux", "efiboot.img"},
        {"EFI", "efiboot.img"}
    };
    for (const auto& rutaCand : candidatosImg) {
        fs::path imgPath = buscarInsensible(dirUsb, rutaCand);
        if (imgPath.empty()) continue;

        std::string dirEfi = crearDirTemporal("usb_efimnt_");
        if (!dirEfi.empty()) {
            std::string salida;
            if (ejecutarComando({"mount", "-o", "ro,loop", imgPath.string(), dirEfi}, "", salida, p) == 0) {
                copiarArbolSimple(dirEfi, dirUsb, p, errMsg);
                if (umount2(dirEfi.c_str(), 0) != 0) umount2(dirEfi.c_str(), MNT_DETACH);
            }
            rmdir(dirEfi.c_str());
        }
        if (tieneBinarioEfi()) return true;
    }

    errMsg = "No se encontro cargador UEFI (EFI/BOOT/BOOTX64.EFI) en la ISO ni en El Torito";
    return false;
}

static bool hayGrubPc() {
    return !buscarBinario("grub-install").empty() &&
           (fs::exists("/usr/lib/grub/i386-pc") || fs::exists("/usr/lib64/grub/i386-pc"));
}

static std::string buscarMbrSyslinux() {
    const std::vector<std::string> rutas = {
        "/usr/lib/syslinux/mbr/mbr.bin",
        "/usr/lib/SYSLINUX/mbr.bin",
        "/usr/share/syslinux/mbr.bin",
        "/usr/lib/syslinux/bios/mbr.bin"
    };
    for (const std::string& r : rutas) {
        if (fs::exists(r)) return r;
    }
    return "";
}

bool prepararArranqueBiosMontado(const Config& c, const fs::path& dirUsb,
                                 InfoArranqueBios& info, Progreso& p, std::string& errMsg) {
    ponerEtapa(p, "Configurando arranque BIOS", 76);

    fs::path grubCfg  = buscarInsensible(dirUsb, {"boot", "grub", "grub.cfg"});
    fs::path grub2Cfg = buscarInsensible(dirUsb, {"boot", "grub2", "grub.cfg"});
    fs::path bootmgr  = buscarInsensible(dirUsb, {"bootmgr"});

    // Caso 1: GRUB2
    if ((!grubCfg.empty() || !grub2Cfg.empty()) && hayGrubPc()) {
        std::string salida;
        int rc = ejecutarComando({"grub-install", "--target=i386-pc",
                                  "--boot-directory=" + (dirUsb / "boot").string(),
                                  "--force", c.disp.ruta},
                                 "", salida, p);
        if (rc == -2) {
            errMsg = "Cancelado instalando GRUB2: la USB quedo incompleta";
            return false;
        }
        if (rc != 0) {
            errMsg = "Error instalando GRUB2 BIOS: " + recortarTexto(salida);
            return false;
        }
        if (grubCfg.empty() && !grub2Cfg.empty()) {
            std::ofstream out(dirUsb / "boot" / "grub" / "grub.cfg");
            out << "configfile /boot/grub2/grub.cfg\n";
        }
        info.instalado = true;
        return true;
    }

    // Caso 2: ISOLINUX / SYSLINUX (se completa al desmontar la particion FAT32)
    const std::vector<std::vector<std::string>> dirsIsoLinux = {
        {"isolinux"}, {"boot", "isolinux"}, {"syslinux"}, {"boot", "syslinux"}
    };
    for (const auto& d : dirsIsoLinux) {
        fs::path encontrado = buscarInsensible(dirUsb, d);
        if (encontrado.empty() || !fs::is_directory(encontrado)) continue;

        fs::path isoCfg = buscarInsensible(encontrado, {"isolinux.cfg"});
        fs::path sysCfg = buscarInsensible(encontrado, {"syslinux.cfg"});
        if (!isoCfg.empty() && sysCfg.empty()) {
            std::error_code ec;
            fs::copy_file(isoCfg, encontrado / "syslinux.cfg", fs::copy_options::overwrite_existing, ec);
        }

        if (c.fs == FS_FAT32 && !buscarBinario("syslinux").empty() && !buscarMbrSyslinux().empty()) {
            std::error_code ec;
            fs::path rel = fs::relative(encontrado, dirUsb, ec);
            info.usaSyslinux = true;
            info.dirRelSyslinux = "/" + rel.generic_string();
            return true;
        }
    }

    // Caso 3: Windows BIOS (bootmgr via GRUB2 ntldr)
    if (!bootmgr.empty() && hayGrubPc()) {
        std::string salida;
        int rc = ejecutarComando({"grub-install", "--target=i386-pc",
                                  "--boot-directory=" + (dirUsb / "boot").string(),
                                  "--force", c.disp.ruta},
                                 "", salida, p);
        if (rc == 0) {
            std::ofstream out(dirUsb / "boot" / "grub" / "grub.cfg");
            out << "set timeout=0\n"
                << "insmod part_msdos\n"
                << "insmod fat\n"
                << "insmod ntfs\n"
                << "insmod ntldr\n"
                << "search --no-floppy --set=root --file /bootmgr\n"
                << "ntldr /bootmgr\n"
                << "boot\n";
            info.instalado = true;
            return true;
        }
    }

    errMsg = "No se pudo instalar el cargador BIOS. Instala 'grub-pc-bin' (GRUB2) o 'syslinux'";
    return false;
}

bool finalizarSyslinuxDesmontado(const Config& c, const std::string& partRuta,
                                 const InfoArranqueBios& info, Progreso& p, std::string& errMsg) {
    ponerEtapa(p, "Instalando cargador SYSLINUX en MBR y particion", 80);

    std::string salida;
    int rc = ejecutarComando({"syslinux", "--install", "-d", info.dirRelSyslinux, partRuta},
                             "", salida, p);
    if (rc == -2) {
        errMsg = "Cancelado instalando SYSLINUX: la USB quedo incompleta";
        return false;
    }
    if (rc != 0) {
        errMsg = "Error instalando SYSLINUX en la particion: " + recortarTexto(salida);
        return false;
    }

    std::string rutaMbr = buscarMbrSyslinux();
    std::ifstream fmbr(rutaMbr, std::ios::binary);
    char codigoMbr[440] = {0};
    fmbr.read(codigoMbr, sizeof(codigoMbr));
    if (fmbr.gcount() < 440) {
        errMsg = "No se pudo leer el codigo MBR de SYSLINUX (" + rutaMbr + ")";
        return false;
    }

    int fd = open(c.disp.ruta.c_str(), O_WRONLY);
    if (fd < 0) {
        errMsg = errorSistema("No se pudo abrir la USB para escribir codigo MBR");
        return false;
    }
    if (pwrite(fd, codigoMbr, sizeof(codigoMbr), 0) != sizeof(codigoMbr) || fsync(fd) != 0) {
        errMsg = errorSistema("Error escribiendo el codigo MBR en la USB");
        close(fd);
        return false;
    }
    close(fd);
    return true;
}

} // namespace iso_interno
