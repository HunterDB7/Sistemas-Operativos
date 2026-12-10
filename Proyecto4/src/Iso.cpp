// Modo ISO: particiona, formatea, copia los archivos de la ISO, pone el arranque y verifica

#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <unistd.h>

#include "Config.hpp"

namespace fs = std::filesystem;

// aqui se montan la ISO y la USB mientras se trabaja
const std::string DIR_ISO = "/tmp/preparador_iso";
const std::string DIR_USB = "/tmp/preparador_usb";

// corre un comando sin mostrar nada, devuelve true si salio bien
static bool correr(const std::string& comando) {
    return system((comando + " > /dev/null 2>&1").c_str()) == 0;
}

// desmonta la ISO y la USB por si quedaron montadas
static void desmontarTodo() {
    correr("umount " + DIR_USB);
    correr("umount " + DIR_ISO);
}

static bool fallar(Progreso& p, const std::string& mensaje) {
    desmontarTodo();
    terminar(p, false, mensaje);
    return false;
}

// suma el tamano de los archivos de la ISO y revisa si hay alguno de mas de 4 GB
static long long tamanoArchivos(bool& hayGrande) {
    long long total = 0;
    hayGrande = false;
    try {
        for (const auto& e : fs::recursive_directory_iterator(DIR_ISO)) {
            if (e.is_symlink() || !e.is_regular_file()) continue;
            long long tam = e.file_size();
            if (tam > 4294967295LL) hayGrande = true;
            total += tam;
        }
    } catch (...) {
        return -1;
    }
    return total;
}

// copia los archivos de la ISO a la USB y va mostrando el progreso
static bool copiarArchivos(Progreso& p, long long total) {
    std::vector<char> buf(1024 * 1024);
    long long copiados = 0;
    try {
        for (const auto& e : fs::recursive_directory_iterator(DIR_ISO)) {
            if (e.is_symlink()) continue;   // FAT32 no tiene enlaces simbolicos
            fs::path destino = DIR_USB / fs::relative(e.path(), DIR_ISO);

            if (e.is_directory()) {
                fs::create_directories(destino);
                continue;
            }

            std::ifstream entrada(e.path(), std::ios::binary);
            std::ofstream salida(destino, std::ios::binary);
            if (!entrada || !salida) return false;

            while (entrada) {
                if (p.cancelar) return false;
                entrada.read(buf.data(), buf.size());
                salida.write(buf.data(), entrada.gcount());
                copiados += entrada.gcount();
                ponerEtapa(p, "Copiando archivos de la ISO", 20 + copiados * 50 / total);
            }
            salida.close();
            if (salida.fail()) return false;
        }
    } catch (...) {
        return false;
    }
    return true;
}

// compara cada archivo de la ISO con el que quedo en la USB
static bool compararArchivos(Progreso& p, long long total, std::string& archivoMalo) {
    std::vector<char> a(1024 * 1024), b(1024 * 1024);
    long long revisados = 0;
    try {
        for (const auto& e : fs::recursive_directory_iterator(DIR_ISO)) {
            if (e.is_symlink() || !e.is_regular_file()) continue;
            fs::path rel = fs::relative(e.path(), DIR_ISO);
            fs::path enUsb = DIR_USB / rel;
            archivoMalo = rel.string();

            if (!fs::exists(enUsb) || fs::file_size(enUsb) != e.file_size()) return false;

            std::ifstream f1(e.path(), std::ios::binary);
            std::ifstream f2(enUsb, std::ios::binary);
            while (f1) {
                if (p.cancelar) return false;
                f1.read(a.data(), a.size());
                f2.read(b.data(), a.size());
                if (f1.gcount() != f2.gcount()) return false;
                if (memcmp(a.data(), b.data(), f1.gcount()) != 0) return false;
                revisados += f1.gcount();
                ponerEtapa(p, "Verificando archivos copiados", 72 + revisados * 18 / total);
            }
        }
    } catch (...) {
        return false;
    }
    return true;
}

bool prepararIso(const Config& c, Progreso& p) {
    std::string disco = c.disp.ruta;
    std::string particion = disco + "1";   // ej: /dev/sdb1
    if (isdigit(disco.back())) particion = disco + "p1";   // ej: /dev/loop3p1
    desmontarTodo();

    ponerEtapa(p, "Comprobando dispositivo", 0);
    if (geteuid() != 0) return fallar(p, "Sin permisos: ejecuta el programa con sudo");
    if (!verificarDispositivo(c.disp)) return fallar(p, "La USB cambio o se desconecto. No se escribio nada");
    if (p.cancelar) return fallar(p, "Cancelado antes de empezar, no se escribio nada");

    ponerEtapa(p, "Desmontando particiones", 2);
    if (!desmontarDispositivo(c.disp)) return fallar(p, "No se pudieron desmontar las particiones de la USB");

    // 1. Tabla de particiones con una sola particion que empieza en 1 MB
    ponerEtapa(p, "Creando particiones", 5);
    std::string tabla;
    if (c.particion == PART_GPT) tabla = "label: gpt\\nstart=2048, type=U\\n";                 // U = particion EFI
    else if (c.fs == FS_FAT32) tabla = "label: dos\\nstart=2048, type=c, bootable\\n";         // c = FAT32
    else tabla = "label: dos\\nstart=2048, type=7, bootable\\n";                               // 7 = NTFS

    if (!correr("printf '" + tabla + "' | sfdisk --wipe always " + disco)) {
        return fallar(p, "Error al crear las particiones con sfdisk");
    }
    // esperar a que el sistema vea la nueva particion
    correr("udevadm settle");
    for (int i = 0; i < 10 && access(particion.c_str(), F_OK) != 0; i++) sleep(1);
    if (access(particion.c_str(), F_OK) != 0) return fallar(p, "No aparecio la particion " + particion);
    if (p.cancelar) return fallar(p, "Cancelado: la USB quedo incompleta");

    // 2. Formato
    ponerEtapa(p, "Formateando la particion", 10);
    std::string comando;
    if (c.fs == FS_FAT32) {
        comando = "mkfs.vfat -F 32 -n '" + c.etiqueta + "'";
        if (c.unidad > 0) comando += " -s " + std::to_string(c.unidad / 512);  // sectores por unidad
        if (!c.rapido) comando += " -c";                                       // completo: revisa sectores malos
    } else {
        comando = "mkfs.ntfs -L '" + c.etiqueta + "'";
        if (c.unidad > 0) comando += " -c " + std::to_string(c.unidad);
        if (c.rapido) comando += " -Q";                                        // rapido: no llena de ceros
    }
    if (!correr(comando + " " + particion)) {
        return fallar(p, "Error al formatear (revisa que esten instalados dosfstools y ntfs-3g)");
    }
    if (p.cancelar) return fallar(p, "Cancelado: la USB quedo formateada pero vacia");

    // 3. Montar la ISO y la USB
    ponerEtapa(p, "Montando la ISO y la USB", 18);
    fs::create_directories(DIR_ISO);
    fs::create_directories(DIR_USB);
    if (!correr("mount -o loop,ro '" + c.img.ruta + "' " + DIR_ISO)) {
        return fallar(p, "No se pudo montar la ISO (imagen danada o no admitida)");
    }
    if (!correr("mount " + particion + " " + DIR_USB)) {
        return fallar(p, "No se pudo montar la particion de la USB");
    }

    // 4. Revisar limite de 4 GB y espacio libre
    bool hayGrande = false;
    long long total = tamanoArchivos(hayGrande);
    if (total <= 0) return fallar(p, "No se pudieron leer los archivos de la ISO");
    if (hayGrande && c.fs == FS_FAT32) return fallar(p, "La ISO tiene archivos de mas de 4 GB y FAT32 no los permite");
    if (total > (long long)fs::space(DIR_USB).available) return fallar(p, "No hay espacio suficiente en la USB");

    // 5. Copiar los archivos
    if (!copiarArchivos(p, total)) {
        if (p.cancelar) return fallar(p, "Cancelado: la USB quedo incompleta y no va a arrancar");
        return fallar(p, "Error copiando archivos a la USB (se desconecto o no hay espacio)");
    }

    // 6. Sincronizar y volver a montar, asi la verificacion lee de la USB y no de la memoria
    ponerEtapa(p, "Sincronizando escrituras pendientes", 70);
    sync();
    correr("umount " + DIR_USB);
    correr("blockdev --flushbufs " + particion);
    if (!correr("mount " + particion + " " + DIR_USB)) {
        return fallar(p, "No se pudo volver a montar la USB para verificar");
    }

    // 7. Verificar los archivos copiados
    std::string archivoMalo;
    if (!compararArchivos(p, total, archivoMalo)) {
        if (p.cancelar) return fallar(p, "Verificacion cancelada: la USB se preparo pero NO se verifico");
        return fallar(p, "Error de verificacion en el archivo " + archivoMalo);
    }

    // 8. Arranque
    ponerEtapa(p, "Configurando el arranque", 92);
    if (c.destino == DEST_UEFI) {
        // el firmware UEFI busca este archivo (en FAT32 no importan las mayusculas)
        if (!fs::exists(DIR_USB + "/EFI/BOOT/BOOTX64.EFI")) {
            return fallar(p, "La ISO no trae EFI/BOOT/BOOTX64.EFI, no puede arrancar en UEFI");
        }
    } else {
        // para BIOS se instala GRUB en el MBR y usa el grub.cfg que trae la ISO
        if (!fs::exists(DIR_USB + "/boot/grub/grub.cfg")) {
            return fallar(p, "La ISO no trae boot/grub/grub.cfg, no se puede preparar para BIOS");
        }
        if (!correr("grub-install --target=i386-pc --force --boot-directory=" + DIR_USB + "/boot " + disco)) {
            return fallar(p, "Error instalando GRUB (instala grub-pc-bin)");
        }
    }
    sync();
    desmontarTodo();

    // 9. Revisar que la tabla de particiones y el formato sean los elegidos
    ponerEtapa(p, "Verificando particiones y formato", 96);
    std::string tipoTabla = ejecutar("blkid -p -o value -s PTTYPE " + disco);
    std::string tipoFs = ejecutar("blkid -p -o value -s TYPE " + particion);
    if (tipoTabla.find(c.particion == PART_GPT ? "gpt" : "dos") == std::string::npos) {
        return fallar(p, "Error de verificacion: la tabla de particiones no es la elegida");
    }
    if (tipoFs.find(c.fs == FS_FAT32 ? "vfat" : "ntfs") == std::string::npos) {
        return fallar(p, "Error de verificacion: el formato de la particion no es el elegido");
    }

    ponerEtapa(p, "Listo", 100);
    terminar(p, true, "Listo: la USB se preparo desde la ISO y se verifico correctamente");
    return true;
}
