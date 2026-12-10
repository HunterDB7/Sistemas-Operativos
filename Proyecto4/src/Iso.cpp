// Modo de preparacion desde ISO (integrante 2)
//
// Pasos que faltan:
//  1. verificarDispositivo() y desmontarDispositivo()
//  2. crear la tabla de particiones (c.particion: MBR o GPT)
//  3. formatear (c.fs, c.etiqueta, c.unidad, c.rapido)
//  4. copiar los archivos de la ISO (c.img.ruta)
//  5. instalar lo necesario para arrancar (c.destino: BIOS o UEFI)
//  6. sincronizar y verificar
// Usar ponerEtapa() para el progreso, revisar p.cancelar y terminar con terminar().

// Modo de preparacion desde ISO (integrante 2)
// Realiza particionado (MBR/GPT), formateo (FAT32/NTFS), copia desde ISO,
// configuracion de arranque (BIOS/UEFI), sincronizacion y verificacion completa.

// Modo de preparacion desde ISO (integrante 2)
// Coordina el flujo completo llamando a los submodulos de disco, arranque y verificacion.

#include "IsoInterno.hpp"

#include <sys/statvfs.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using namespace iso_interno;

bool prepararIso(const Config& c, Progreso& p) {
    RecursosTemporales rec;
    std::string errMsg;

    // 1. Verificar permisos y herramientas necesarias
    ponerEtapa(p, "Comprobando permisos y herramientas", 1);
    if (geteuid() != 0) {
        terminar(p, false, "Sin permisos: ejecuta la aplicacion con sudo");
        return false;
    }
    if (buscarBinario("sfdisk").empty()) {
        terminar(p, false, "Falta la herramienta 'sfdisk' (paquete util-linux)");
        return false;
    }
    if (c.fs == FS_FAT32 && buscarBinario("mkfs.vfat").empty()) {
        terminar(p, false, "Falta 'mkfs.vfat' para formatear FAT32 (instala dosfstools)");
        return false;
    }
    if (c.fs == FS_NTFS && buscarBinario("mkfs.ntfs").empty()) {
        terminar(p, false, "Falta 'mkfs.ntfs' para formatear NTFS (instala ntfs-3g)");
        return false;
    }

    // 2. Revalidar identidad del dispositivo y desmontar particiones
    ponerEtapa(p, "Comprobando dispositivo USB", 3);
    if (!verificarDispositivo(c.disp)) {
        terminar(p, false, "La USB cambio o se desconecto. No se escribio nada");
        return false;
    }
    if (p.cancelar) {
        terminar(p, false, "Operacion cancelada antes de modificar la USB");
        return false;
    }

    ponerEtapa(p, "Desmontando particiones existentes", 5);
    if (!desmontarDispositivo(c.disp)) {
        terminar(p, false, "No se pudieron desmontar las particiones actuales de la USB");
        return false;
    }

    // 3. Limpiar cabeceras y crear tabla de particiones (MBR o GPT)
    ponerEtapa(p, c.particion == PART_GPT ? "Creando particion GPT" : "Creando particion MBR", 8);
    if (!limpiarCabecerasDisco(c.disp.ruta, static_cast<uint64_t>(c.disp.tamano), errMsg) ||
        !crearTablaParticiones(c, p, errMsg)) {
        terminar(p, false, errMsg);
        return false;
    }

    std::string partRuta = rutaParticion(c.disp.ruta, 1);

    // 4. Formatear particion (FAT32 o NTFS)
    if (!formatearParticion(c, partRuta, p, errMsg)) {
        terminar(p, false, errMsg);
        return false;
    }

    // 5. Montar ISO y volumen USB
    ponerEtapa(p, "Montando imagen ISO y volumen USB", 28);
    rec.dirIso = crearDirTemporal("usb_iso_");
    rec.dirUsb = crearDirTemporal("usb_dst_");
    if (rec.dirIso.empty() || rec.dirUsb.empty()) {
        terminar(p, false, "No se pudieron crear directorios temporales en /tmp");
        return false;
    }

    std::string salidaMount;
    if (ejecutarComando({"mount", "-o", "ro,loop", c.img.ruta, rec.dirIso}, "", salidaMount, p) != 0) {
        terminar(p, false, "No se pudo montar la ISO (imagen no admitida o corrupta): " + recortarTexto(salidaMount));
        return false;
    }
    rec.isoMontada = true;

    if (!montarParticionUsb(partRuta, rec.dirUsb, c.fs, false, salidaMount, p)) {
        terminar(p, false, "No se pudo montar la particion recien formateada: " + recortarTexto(salidaMount));
        return false;
    }
    rec.usbMontada = true;

    // 6. Escanear archivos, validar limite de 4 GB (FAT32) y espacio libre
    ponerEtapa(p, "Analizando archivos y capacidad disponible", 29);
    std::vector<fs::path> directorios;
    std::vector<std::pair<fs::path, fs::path>> listaArchivos;
    uint64_t totalBytes = 0;

    std::error_code ec;
    for (const auto& entry : fs::recursive_directory_iterator(rec.dirIso, fs::directory_options::skip_permission_denied, ec)) {
        if (p.cancelar) {
            terminar(p, false, "Cancelado analizando la ISO: la USB fue formateada pero esta vacia");
            return false;
        }
        fs::path rel = fs::relative(entry.path(), rec.dirIso, ec);
        if (ec) continue;

        if (entry.is_symlink(ec)) {
            if (fs::is_regular_file(entry.path(), ec)) {
                uint64_t tam = fs::file_size(entry.path(), ec);
                if (!ec) {
                    if (c.fs == FS_FAT32 && tam > LIMITE_FAT32) {
                        terminar(p, false, "El archivo '" + rel.string() + "' supera el limite de 4 GB de FAT32");
                        return false;
                    }
                    totalBytes += tam;
                    listaArchivos.push_back({entry.path(), rel});
                }
            }
            continue;
        }

        if (entry.is_directory(ec)) {
            directorios.push_back(rel);
        } else if (entry.is_regular_file(ec)) {
            uint64_t tam = entry.file_size(ec);
            if (!ec) {
                if (c.fs == FS_FAT32 && tam > LIMITE_FAT32) {
                    terminar(p, false, "El archivo '" + rel.string() + "' supera el limite de 4 GB de FAT32");
                    return false;
                }
                totalBytes += tam;
                listaArchivos.push_back({entry.path(), rel});
            }
        }
    }

    if (listaArchivos.empty()) {
        terminar(p, false, "La imagen ISO no contiene archivos copiables o su formato no es compatible");
        return false;
    }

    struct statvfs vfs {};
    if (statvfs(rec.dirUsb.c_str(), &vfs) == 0) {
        uint64_t libre = static_cast<uint64_t>(vfs.f_bavail) * static_cast<uint64_t>(vfs.f_frsize);
        if (totalBytes + MARGEN_ESPACIO > libre) {
            terminar(p, false, "Capacidad insuficiente en la USB: se requieren " +
                     textoTamano(static_cast<long long>(totalBytes + MARGEN_ESPACIO)) +
                     " y hay " + textoTamano(static_cast<long long>(libre)));
            return false;
        }
    }

    // 7. Copiar archivos registrando sus hashes
    ponerEtapa(p, "Copiando archivos de la ISO", 30);
    for (const fs::path& dirRel : directorios) {
        fs::create_directories(fs::path(rec.dirUsb) / dirRel, ec);
    }

    std::vector<ArchivoCopiado> copiados;
    copiados.reserve(listaArchivos.size());
    uint64_t bytesCopiados = 0;

    for (const auto& par : listaArchivos) {
        fs::path dst = fs::path(rec.dirUsb) / par.second;
        fs::create_directories(dst.parent_path(), ec);

        uint64_t hash = 0, tam = 0;
        if (!copiarArchivoUnico(par.first, dst, bytesCopiados, totalBytes, hash, tam, p, errMsg)) {
            terminar(p, false, errMsg);
            return false;
        }
        copiados.push_back({par.second.generic_string(), tam, hash});
    }

    // 8. Configurar arranque (UEFI o BIOS)
    InfoArranqueBios infoBios;
    bool arranqueOk = (c.destino == DEST_UEFI)
        ? configurarArranqueUefi(c, rec.dirUsb, p, errMsg)
        : prepararArranqueBiosMontado(c, rec.dirUsb, infoBios, p, errMsg);
    if (!arranqueOk) {
        terminar(p, false, errMsg);
        return false;
    }

    // 9. Sincronizar, desmontar y finalizar SYSLINUX si corresponde
    ponerEtapa(p, "Sincronizando escrituras pendientes", 82);
    sync();
    rec.desmontarUsb();
    rec.desmontarIso();

    if (c.destino == DEST_BIOS && infoBios.usaSyslinux) {
        if (!finalizarSyslinuxDesmontado(c, partRuta, infoBios, p, errMsg)) {
            terminar(p, false, errMsg);
            return false;
        }
        sync();
    }

    vaciarCacheBloque(partRuta);
    vaciarCacheBloque(c.disp.ruta);

    // 10. Verificar particiones, formato y archivos copiados
    ponerEtapa(p, "Verificando particiones y formato", 85);
    if (!verificarEstructuraDisco(c, partRuta, errMsg)) {
        terminar(p, false, errMsg);
        return false;
    }

    if (!montarParticionUsb(partRuta, rec.dirUsb, c.fs, true, salidaMount, p)) {
        terminar(p, false, "Verificacion fallida: no se pudo remontar la USB: " + recortarTexto(salidaMount));
        return false;
    }
    rec.usbMontada = true;

    ponerEtapa(p, "Verificando archivos en la USB", 86);
    if (!verificarArchivosCopiados(c, rec.dirUsb, copiados, totalBytes, p, errMsg)) {
        terminar(p, false, errMsg);
        return false;
    }

    rec.desmontarUsb();
    ponerEtapa(p, "Completado", 100);
    terminar(p, true, "Listo: USB preparada desde ISO y verificada correctamente");
    return true;
}
