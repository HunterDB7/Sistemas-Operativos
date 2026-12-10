// preparar_usb.c: prepara la USB (crea la particion FAT32 y copia BOOTX64.EFI) para que arranque
// Proyecto 3 - Sistemas Operativos
// Hay que ejecutarlo como administrador

#define _WIN32_WINNT 0x0601
#include <windows.h>
#include <winioctl.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>

#define MAX_DRIVES           16
#define MAX_LOCKED_VOLUMES   16
#define SECTOR_SIZE          512ULL
#define PART_START_LBA       2048ULL            // la particion empieza en el sector 2048
#define MIN_USB_BYTES        (64ULL * 1024ULL * 1024ULL) // minimo 64 MB
#define IO_CHUNK_BYTES       (64ULL * 1024ULL)  // escribimos de 64 KB en 64 KB

typedef struct {
    DWORD      diskNumber;
    uint64_t   sizeBytes;
    DWORD      bytesPerSector;
    char       vendor[64];
    char       product[64];
    char       serial[64];
    STORAGE_BUS_TYPE busType;
    BOOLEAN    removable;
    bool       isSystemDisk;
} DiskInfo;

static void print_win32_error(const char *context, DWORD errCode) {
    char msg[512] = {0};
    DWORD len = FormatMessageA(
        FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        NULL, errCode, 0, msg, sizeof(msg) - 1, NULL
    );
    while (len > 0 && (msg[len - 1] == '\r' || msg[len - 1] == '\n')) {
        msg[--len] = '\0';
    }
    fprintf(stderr, "\n[ERROR] %s (Codigo %lu: %s)\n",
            context, (unsigned long)errCode, len ? msg : "Error desconocido");
}

// barra de progreso
static void draw_progress(const char *stage, int percent) {
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    const int width = 30;
    int filled = (percent * width) / 100;
    printf("\r[");
    for (int i = 0; i < width; i++) {
        putchar(i < filled ? '#' : '-');
    }
    printf("] %3d%% - %-38s", percent, stage);
    fflush(stdout);
}

static bool is_running_as_admin(void) {
    HANDLE hToken = NULL;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &hToken)) {
        return false;
    }
    TOKEN_ELEVATION elev = {0};
    DWORD size = 0;
    BOOL ok = GetTokenInformation(hToken, TokenElevation, &elev, sizeof(elev), &size);
    CloseHandle(hToken);
    return (ok && elev.TokenIsElevated != 0);
}

static void trim_spaces(char *s) {
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t' || s[len - 1] == '\r' || s[len - 1] == '\n')) {
        s[--len] = '\0';
    }
    char *start = s;
    while (*start == ' ' || *start == '\t') start++;
    if (start != s) memmove(s, start, strlen(start) + 1);
}

// busca en que disco esta Windows para no tocarlo
static DWORD get_system_disk_number(void) {
    wchar_t winDir[MAX_PATH] = {0};
    if (!GetWindowsDirectoryW(winDir, MAX_PATH) || winDir[0] == L'\0') {
        return (DWORD)-1;
    }
    wchar_t volPath[16];
    swprintf(volPath, 16, L"\\\\.\\%c:", winDir[0]);

    HANDLE hVol = CreateFileW(volPath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              NULL, OPEN_EXISTING, 0, NULL);
    if (hVol == INVALID_HANDLE_VALUE) {
        return (DWORD)-1;
    }

    STORAGE_DEVICE_NUMBER sdn = {0};
    DWORD bytesRet = 0;
    DWORD sysDisk = (DWORD)-1;
    if (DeviceIoControl(hVol, IOCTL_STORAGE_GET_DEVICE_NUMBER,
                        NULL, 0, &sdn, sizeof(sdn), &bytesRet, NULL)) {
        sysDisk = sdn.DeviceNumber;
    }
    CloseHandle(hVol);
    return sysDisk;
}

// lee los datos de un disco
static bool query_disk_info(DWORD diskNum, DWORD sysDiskNum, DiskInfo *out) {
    memset(out, 0, sizeof(*out));
    out->diskNumber = diskNum;
    out->isSystemDisk = (diskNum == sysDiskNum);

    wchar_t path[64];
    swprintf(path, 64, L"\\\\.\\PhysicalDrive%lu", (unsigned long)diskNum);

    HANDLE hDisk = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               NULL, OPEN_EXISTING, 0, NULL);
    if (hDisk == INVALID_HANDLE_VALUE) {
        return false;
    }

    // tamano del disco
    DISK_GEOMETRY_EX geom = {0};
    DWORD bytesRet = 0;
    if (!DeviceIoControl(hDisk, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX,
                         NULL, 0, &geom, sizeof(geom), &bytesRet, NULL)) {
        CloseHandle(hDisk);
        return false;
    }
    out->sizeBytes = (uint64_t)geom.DiskSize.QuadPart;
    out->bytesPerSector = geom.Geometry.BytesPerSector;

    // tipo de conexion, marca, modelo y serial
    STORAGE_PROPERTY_QUERY query = {0};
    query.PropertyId = StorageDeviceProperty;
    query.QueryType  = PropertyStandardQuery;

    BYTE descBuf[1024] = {0};
    if (DeviceIoControl(hDisk, IOCTL_STORAGE_QUERY_PROPERTY,
                        &query, sizeof(query), descBuf, sizeof(descBuf), &bytesRet, NULL)) {
        STORAGE_DEVICE_DESCRIPTOR *desc = (STORAGE_DEVICE_DESCRIPTOR *)descBuf;
        out->busType   = desc->BusType;
        out->removable = desc->RemovableMedia;

        if (desc->VendorIdOffset && desc->VendorIdOffset < bytesRet) {
            snprintf(out->vendor, sizeof(out->vendor), "%s", (char *)(descBuf + desc->VendorIdOffset));
            trim_spaces(out->vendor);
        }
        if (desc->ProductIdOffset && desc->ProductIdOffset < bytesRet) {
            snprintf(out->product, sizeof(out->product), "%s", (char *)(descBuf + desc->ProductIdOffset));
            trim_spaces(out->product);
        }
        if (desc->SerialNumberOffset && desc->SerialNumberOffset < bytesRet) {
            snprintf(out->serial, sizeof(out->serial), "%s", (char *)(descBuf + desc->SerialNumberOffset));
            trim_spaces(out->serial);
        }
    }

    CloseHandle(hDisk);
    return true;
}

// solo aceptamos USB que no sean el disco del sistema
static bool is_valid_target_usb(const DiskInfo *d) {
    if (d->isSystemDisk) return false;
    if (d->busType != BusTypeUsb) return false;
    if (d->sizeBytes < MIN_USB_BYTES) return false;
    if (d->bytesPerSector != SECTOR_SIZE) return false;
    return true;
}

// desmonta las particiones que ya tenga la USB
static int lock_and_dismount_disk_volumes(DWORD targetDisk, HANDLE lockedHandles[], int maxHandles) {
    int count = 0;
    wchar_t volName[MAX_PATH] = {0};
    HANDLE hFind = FindFirstVolumeW(volName, MAX_PATH);
    if (hFind == INVALID_HANDLE_VALUE) return 0;

    do {
        size_t len = wcslen(volName);
        if (len == 0) continue;

        wchar_t volOpen[MAX_PATH];
        wcsncpy(volOpen, volName, MAX_PATH - 1);
        volOpen[MAX_PATH - 1] = L'\0';
        if (volOpen[len - 1] == L'\\') volOpen[len - 1] = L'\0';

        HANDLE hVol = CreateFileW(volOpen, GENERIC_READ | GENERIC_WRITE,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE,
                                  NULL, OPEN_EXISTING, 0, NULL);
        if (hVol == INVALID_HANDLE_VALUE) continue;

        BYTE extBuf[sizeof(VOLUME_DISK_EXTENTS) + 8 * sizeof(DISK_EXTENT)] = {0};
        DWORD bytesRet = 0;
        bool belongsToDisk = false;

        if (DeviceIoControl(hVol, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS,
                            NULL, 0, extBuf, sizeof(extBuf), &bytesRet, NULL)) {
            VOLUME_DISK_EXTENTS *ext = (VOLUME_DISK_EXTENTS *)extBuf;
            for (DWORD i = 0; i < ext->NumberOfDiskExtents; i++) {
                if (ext->Extents[i].DiskNumber == targetDisk) {
                    belongsToDisk = true;
                    break;
                }
            }
        }

        if (belongsToDisk && count < maxHandles) {
            DWORD dummy = 0;
            DeviceIoControl(hVol, FSCTL_LOCK_VOLUME, NULL, 0, NULL, 0, &dummy, NULL);
            DeviceIoControl(hVol, FSCTL_DISMOUNT_VOLUME, NULL, 0, NULL, 0, &dummy, NULL);
            lockedHandles[count++] = hVol; // lo dejamos abierto hasta terminar
        } else {
            CloseHandle(hVol);
        }
    } while (FindNextVolumeW(hFind, volName, MAX_PATH));

    FindVolumeClose(hFind);
    return count;
}

// escribe en una posicion del disco
static bool write_all_at(HANDLE hDisk, uint64_t byteOffset, const void *buf, DWORD len) {
    LARGE_INTEGER li;
    li.QuadPart = (LONGLONG)byteOffset;
    if (!SetFilePointerEx(hDisk, li, NULL, FILE_BEGIN)) {
        print_win32_error("No se pudo mover la posicion en el disco", GetLastError());
        return false;
    }
    DWORD written = 0;
    if (!WriteFile(hDisk, buf, len, &written, NULL) || written != len) {
        print_win32_error("No se pudo escribir en la USB (se desconecto?)", GetLastError());
        return false;
    }
    return true;
}

// tamano del cluster segun el tamano de la particion
static uint8_t choose_sectors_per_cluster(uint64_t partSectors) {
    uint64_t partMB = (partSectors * SECTOR_SIZE) / (1024ULL * 1024ULL);
    if (partMB < 260)   return 1;
    if (partMB < 512)   return 2;
    if (partMB < 8192)  return 8;
    if (partMB < 16384) return 16;
    if (partMB < 32768) return 32;
    return 64;
}

// lee de una posicion del disco
static bool read_all_at(HANDLE hDisk, uint64_t byteOffset, void *buf, DWORD len) {
    LARGE_INTEGER li;
    li.QuadPart = (LONGLONG)byteOffset;
    DWORD leidos = 0;
    if (!SetFilePointerEx(hDisk, li, NULL, FILE_BEGIN)) return false;
    if (!ReadFile(hDisk, buf, len, &leidos, NULL) || leidos != len) return false;
    return true;
}

// llena una entrada de carpeta de FAT32 (32 bytes)
static void poner_entrada(BYTE *e, const char *nombre, BYTE atributo, uint32_t cluster, uint32_t tamano) {
    memcpy(e, nombre, 11);               // nombre en formato 8.3, ej: "BOOTX64 EFI"
    e[11] = atributo;                    // 0x10 = carpeta, 0x20 = archivo
    *(uint16_t *)(e + 20) = (uint16_t)(cluster >> 16);
    *(uint16_t *)(e + 26) = (uint16_t)(cluster & 0xFFFF);
    *(uint32_t *)(e + 28) = tamano;
}

// crea la particion, la formatea en FAT32 y escribe EFI\BOOT\BOOTX64.EFI
// todo se escribe directo en el disco, sin que Windows monte la USB a la mitad
static bool preparar_disco(const DiskInfo *disk, const BYTE *efi, uint32_t efiSize) {
    HANDLE locked[MAX_LOCKED_VOLUMES] = {0};
    int lockedCount = 0;
    HANDLE hDisk = INVALID_HANDLE_VALUE;
    BYTE *zeroBuf = NULL;
    BYTE *buf = NULL;
    BYTE *copia = NULL;
    bool ok = false;
    DWORD bytesRet = 0;

    draw_progress("Desmontando la USB...", 5);
    lockedCount = lock_and_dismount_disk_volumes(disk->diskNumber, locked, MAX_LOCKED_VOLUMES);

    wchar_t diskPath[64];
    swprintf(diskPath, 64, L"\\\\.\\PhysicalDrive%lu", (unsigned long)disk->diskNumber);
    hDisk = CreateFileW(diskPath, GENERIC_READ | GENERIC_WRITE,
                        FILE_SHARE_READ | FILE_SHARE_WRITE,
                        NULL, OPEN_EXISTING, 0, NULL);
    if (hDisk == INVALID_HANDLE_VALUE) {
        print_win32_error("No se pudo abrir la USB para escritura", GetLastError());
        goto cleanup;
    }

    zeroBuf = (BYTE *)calloc(1, IO_CHUNK_BYTES);
    if (!zeroBuf) {
        fprintf(stderr, "\n[ERROR] No hay memoria.\n");
        goto cleanup;
    }

    // borramos el inicio de la particion vieja, asi Windows no la reconoce
    // mientras estamos escribiendo (si la reconoce puede escribir encima)
    if (!write_all_at(hDisk, PART_START_LBA * SECTOR_SIZE, zeroBuf, (DWORD)IO_CHUNK_BYTES)) goto cleanup;

    // crear la tabla MBR
    draw_progress("Creando tabla MBR...", 12);
    CREATE_DISK cd = {0};
    cd.PartitionStyle = PARTITION_STYLE_MBR;
    cd.Mbr.Signature  = GetTickCount() ^ 0x5A5A1234UL;
    if (!DeviceIoControl(hDisk, IOCTL_DISK_CREATE_DISK, &cd, sizeof(cd), NULL, 0, &bytesRet, NULL)) {
        print_win32_error("No se pudo crear la tabla MBR", GetLastError());
        goto cleanup;
    }

    // tamano de la particion (con MBR maximo 2 TB)
    uint64_t totalDiskSectors = disk->sizeBytes / SECTOR_SIZE;
    if (totalDiskSectors <= PART_START_LBA + 131072ULL) {
        fprintf(stderr, "\n[ERROR] La USB es muy pequena.\n");
        goto cleanup;
    }
    uint64_t partSectors64 = totalDiskSectors - PART_START_LBA;
    if (partSectors64 > 0xFFFFFFFFULL) {
        partSectors64 = 0xFFFFFF00ULL;
    }
    uint32_t totSec32 = (uint32_t)partSectors64;

    // una sola particion FAT32 (tipo 0x0C)
    DRIVE_LAYOUT_INFORMATION_EX layout = {0};
    layout.PartitionStyle = PARTITION_STYLE_MBR;
    layout.PartitionCount = 1;
    layout.Mbr.Signature  = cd.Mbr.Signature;

    PARTITION_INFORMATION_EX *p = &layout.PartitionEntry[0];
    p->PartitionStyle                 = PARTITION_STYLE_MBR;
    p->StartingOffset.QuadPart        = (LONGLONG)(PART_START_LBA * SECTOR_SIZE);
    p->PartitionLength.QuadPart       = (LONGLONG)((uint64_t)totSec32 * SECTOR_SIZE);
    p->PartitionNumber                = 1;
    p->RewritePartition               = TRUE;
    p->Mbr.PartitionType              = PARTITION_FAT32_XINT13;
    p->Mbr.BootIndicator              = TRUE;
    p->Mbr.RecognizedPartition        = TRUE;
    p->Mbr.HiddenSectors              = (DWORD)PART_START_LBA;

    if (!DeviceIoControl(hDisk, IOCTL_DISK_SET_DRIVE_LAYOUT_EX,
                         &layout, sizeof(layout), NULL, 0, &bytesRet, NULL)) {
        print_win32_error("No se pudo crear la particion", GetLastError());
        goto cleanup;
    }

    // calcular los datos de FAT32
    draw_progress("Formateando en FAT32...", 20);
    uint8_t  secPerClus = choose_sectors_per_cluster(totSec32);
    uint16_t rsvdSecCnt = 32;
    uint8_t  numFATs    = 2;

    uint64_t tmpVal1 = (uint64_t)totSec32 - rsvdSecCnt;
    uint64_t tmpVal2 = (256ULL * secPerClus + numFATs) / 2ULL;
    uint32_t fatSz32 = (uint32_t)((tmpVal1 + tmpVal2 - 1ULL) / tmpVal2);

    uint32_t dataSec = totSec32 - rsvdSecCnt - (numFATs * fatSz32);
    uint32_t countOfClusters = dataSec / secPerClus;
    if (countOfClusters < 65525U) {
        fprintf(stderr, "\n[ERROR] La particion es muy pequena para FAT32.\n");
        goto cleanup;
    }

    uint64_t partBase = PART_START_LBA * SECTOR_SIZE;
    uint32_t bytesClus = secPerClus * (uint32_t)SECTOR_SIZE;
    uint32_t efiClus = (efiSize + bytesClus - 1) / bytesClus; // clusters que ocupa el archivo
    // primer sector de datos (cluster 2)
    uint64_t primerDato = PART_START_LBA + rsvdSecCnt + (uint64_t)numFATs * fatSz32;

    // poner en cero los sectores reservados
    if (!write_all_at(hDisk, partBase, zeroBuf, (DWORD)(rsvdSecCnt * SECTOR_SIZE))) goto cleanup;

    // escribir las dos tablas FAT en cero
    uint64_t totalFatSectors = (uint64_t)numFATs * fatSz32;
    uint64_t writtenFatSectors = 0;
    for (uint8_t f = 0; f < numFATs; f++) {
        uint32_t rem = fatSz32;
        uint64_t curSec = PART_START_LBA + rsvdSecCnt + ((uint64_t)f * fatSz32);
        while (rem > 0) {
            uint32_t chunkSecs = (uint32_t)(IO_CHUNK_BYTES / SECTOR_SIZE);
            if (chunkSecs > rem) chunkSecs = rem;
            if (!write_all_at(hDisk, curSec * SECTOR_SIZE, zeroBuf, chunkSecs * (DWORD)SECTOR_SIZE)) {
                goto cleanup;
            }
            curSec += chunkSecs;
            rem -= chunkSecs;
            writtenFatSectors += chunkSecs;

            int pct = 20 + (int)((writtenFatSectors * 50ULL) / totalFatSectors);
            draw_progress("Escribiendo tablas FAT32...", pct);
        }
    }

    // llenar el inicio de la FAT:
    // cluster 2 = carpeta raiz, 3 = carpeta EFI, 4 = carpeta BOOT, 5 en adelante = BOOTX64.EFI
    uint32_t fatBytes = (((5 + efiClus) * 4 + 511) / 512) * 512;
    buf = (BYTE *)calloc(1, fatBytes);
    if (!buf) {
        fprintf(stderr, "\n[ERROR] No hay memoria.\n");
        goto cleanup;
    }
    uint32_t *fat = (uint32_t *)buf;
    fat[0] = 0x0FFFFFF8UL;
    fat[1] = 0x0FFFFFFFUL;
    fat[2] = 0x0FFFFFFFUL;  // 0x0FFFFFFF = fin de la cadena
    fat[3] = 0x0FFFFFFFUL;
    fat[4] = 0x0FFFFFFFUL;
    for (uint32_t i = 0; i < efiClus; i++) {
        if (i == efiClus - 1) fat[5 + i] = 0x0FFFFFFFUL;
        else                  fat[5 + i] = 5 + i + 1; // apunta al siguiente cluster
    }
    for (uint8_t f = 0; f < numFATs; f++) {
        uint64_t fatStartSec = PART_START_LBA + rsvdSecCnt + ((uint64_t)f * fatSz32);
        if (!write_all_at(hDisk, fatStartSec * SECTOR_SIZE, buf, fatBytes)) goto cleanup;
    }
    free(buf);
    buf = NULL;

    // carpetas y archivo
    draw_progress("Copiando EFI\\BOOT\\BOOTX64.EFI...", 75);
    buf = (BYTE *)calloc(efiClus, bytesClus); // alcanza para un cluster y para el archivo
    if (!buf) {
        fprintf(stderr, "\n[ERROR] No hay memoria.\n");
        goto cleanup;
    }

    // carpeta raiz (cluster 2): solo tiene la carpeta EFI
    poner_entrada(buf, "EFI        ", 0x10, 3, 0);
    if (!write_all_at(hDisk, (primerDato + 0 * secPerClus) * SECTOR_SIZE, buf, bytesClus)) goto cleanup;

    // carpeta EFI (cluster 3): ".", ".." y la carpeta BOOT
    memset(buf, 0, bytesClus);
    poner_entrada(buf,      ".          ", 0x10, 3, 0);
    poner_entrada(buf + 32, "..         ", 0x10, 0, 0); // 0 = la raiz
    poner_entrada(buf + 64, "BOOT       ", 0x10, 4, 0);
    if (!write_all_at(hDisk, (primerDato + 1 * secPerClus) * SECTOR_SIZE, buf, bytesClus)) goto cleanup;

    // carpeta BOOT (cluster 4): ".", ".." y el archivo BOOTX64.EFI
    memset(buf, 0, bytesClus);
    poner_entrada(buf,      ".          ", 0x10, 4, 0);
    poner_entrada(buf + 32, "..         ", 0x10, 3, 0);
    poner_entrada(buf + 64, "BOOTX64 EFI", 0x20, 5, efiSize);
    if (!write_all_at(hDisk, (primerDato + 2 * secPerClus) * SECTOR_SIZE, buf, bytesClus)) goto cleanup;

    // contenido de BOOTX64.EFI (desde el cluster 5)
    memset(buf, 0, (size_t)efiClus * bytesClus);
    memcpy(buf, efi, efiSize);
    if (!write_all_at(hDisk, (primerDato + 3 * secPerClus) * SECTOR_SIZE, buf, efiClus * bytesClus)) goto cleanup;

    // armar el sector de arranque de FAT32 y el FSInfo
    BYTE vbr[512] = {0};
    vbr[0] = 0xEB; vbr[1] = 0x58; vbr[2] = 0x90;
    memcpy(vbr + 3,  "MSDOS5.0", 8);
    *(uint16_t *)(vbr + 11) = 512;
    vbr[13] = secPerClus;
    *(uint16_t *)(vbr + 14) = rsvdSecCnt;
    vbr[16] = numFATs;
    vbr[21] = 0xF8;
    *(uint16_t *)(vbr + 24) = 63;
    *(uint16_t *)(vbr + 26) = 255;
    *(uint32_t *)(vbr + 28) = (uint32_t)PART_START_LBA;
    *(uint32_t *)(vbr + 32) = totSec32;
    *(uint32_t *)(vbr + 36) = fatSz32;
    *(uint32_t *)(vbr + 44) = 2;    // cluster de la raiz
    *(uint16_t *)(vbr + 48) = 1;    // sector del FSInfo
    *(uint16_t *)(vbr + 50) = 6;    // copia del sector de arranque
    vbr[64] = 0x80;
    vbr[66] = 0x29;
    *(uint32_t *)(vbr + 67) = GetTickCount() ^ 0xCAFEBABEUL;
    memcpy(vbr + 71, "UEFI_BOOT  ", 11);
    memcpy(vbr + 82, "FAT32   ", 8);
    vbr[510] = 0x55; vbr[511] = 0xAA;

    BYTE fsinfo[512] = {0};
    *(uint32_t *)(fsinfo + 0)   = 0x41615252UL;
    *(uint32_t *)(fsinfo + 484) = 0x61417272UL;
    *(uint32_t *)(fsinfo + 488) = countOfClusters - 3 - efiClus; // clusters libres
    *(uint32_t *)(fsinfo + 492) = 5 + efiClus;                   // siguiente cluster libre
    fsinfo[510] = 0x55; fsinfo[511] = 0xAA;

    // el sector de arranque va de ultimo, asi Windows solo reconoce la USB cuando ya esta todo
    if (!write_all_at(hDisk, partBase + 1 * SECTOR_SIZE, fsinfo, 512)) goto cleanup;
    if (!write_all_at(hDisk, partBase + 7 * SECTOR_SIZE, fsinfo, 512)) goto cleanup;
    if (!write_all_at(hDisk, partBase + 6 * SECTOR_SIZE, vbr,    512)) goto cleanup;
    if (!write_all_at(hDisk, partBase + 0 * SECTOR_SIZE, vbr,    512)) goto cleanup;

    if (!FlushFileBuffers(hDisk)) {
        print_win32_error("No se pudo terminar de escribir en la USB", GetLastError());
        goto cleanup;
    }

    // verificar leyendo directo desde la USB
    draw_progress("Verificando...", 90);
    BYTE sec[512];
    if (!read_all_at(hDisk, 0, sec, 512) || sec[510] != 0x55 || sec[511] != 0xAA) {
        fprintf(stderr, "\n[ERROR] El MBR no quedo bien.\n");
        goto cleanup;
    }
    if (!read_all_at(hDisk, partBase, sec, 512) || memcmp(sec + 82, "FAT32   ", 8) != 0) {
        fprintf(stderr, "\n[ERROR] El sector de arranque FAT32 no quedo bien.\n");
        goto cleanup;
    }
    copia = (BYTE *)calloc(efiClus, bytesClus);
    if (!copia) {
        fprintf(stderr, "\n[ERROR] No hay memoria.\n");
        goto cleanup;
    }
    if (!read_all_at(hDisk, (primerDato + 3 * secPerClus) * SECTOR_SIZE, copia, efiClus * bytesClus) ||
        memcmp(copia, efi, efiSize) != 0) {
        fprintf(stderr, "\n[ERROR] BOOTX64.EFI no quedo igual al original.\n");
        goto cleanup;
    }

    // cerramos los volumenes viejos y le avisamos a Windows que la USB cambio
    for (int i = 0; i < lockedCount; i++) {
        CloseHandle(locked[i]);
        locked[i] = NULL;
    }
    lockedCount = 0;
    DeviceIoControl(hDisk, IOCTL_DISK_UPDATE_PROPERTIES, NULL, 0, NULL, 0, &bytesRet, NULL);

    draw_progress("Listo", 100);
    printf("\n");
    ok = true;

cleanup:
    free(zeroBuf);
    free(buf);
    buf = NULL;
    free(copia);
    for (int i = 0; i < lockedCount; i++) {
        if (locked[i]) CloseHandle(locked[i]);
    }
    if (hDisk != INVALID_HANDLE_VALUE) CloseHandle(hDisk);
    return ok;
}

int main(int argc, char *argv[]) {
    printf("=== Preparar USB booteable (UEFI) ===\n\n");

    if (!is_running_as_admin()) {
        fprintf(stderr, "[ERROR] Hay que ejecutar el programa como administrador.\n");
        return 1;
    }

    // archivo a copiar (se puede pasar otro como argumento)
    wchar_t srcEfi[MAX_PATH] = L"esp\\EFI\\BOOT\\BOOTX64.EFI";
    if (argc >= 2) {
        MultiByteToWideChar(CP_UTF8, 0, argv[1], -1, srcEfi, MAX_PATH);
    }

    DWORD attr = GetFileAttributesW(srcEfi);
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY)) {
        fprintf(stderr, "[ERROR] No se encontro '%ls'.\n", srcEfi);
        fprintf(stderr, "        Ejecuta el programa dentro de la carpeta Proyecto3.\n");
        return 1;
    }

    // leemos BOOTX64.EFI completo en memoria
    FILE *f = _wfopen(srcEfi, L"rb");
    if (!f) {
        fprintf(stderr, "[ERROR] No se pudo abrir '%ls'.\n", srcEfi);
        return 1;
    }
    fseek(f, 0, SEEK_END);
    uint32_t efiSize = (uint32_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    if (efiSize == 0) {
        fprintf(stderr, "[ERROR] BOOTX64.EFI esta vacio.\n");
        fclose(f);
        return 1;
    }
    BYTE *efi = (BYTE *)malloc(efiSize);
    fread(efi, 1, efiSize, f);
    fclose(f);

    DWORD sysDisk = get_system_disk_number();
    DiskInfo usbList[MAX_DRIVES];
    int usbCount = 0;

    printf("Dispositivos detectados:\n");
    printf("-------------------------------------------------------------------------\n");
    for (DWORD i = 0; i < MAX_DRIVES; i++) {
        DiskInfo d;
        if (!query_disk_info(i, sysDisk, &d)) continue;

        double gb = (double)d.sizeBytes / (1024.0 * 1024.0 * 1024.0);
        if (is_valid_target_usb(&d)) {
            usbList[usbCount] = d;
            printf(" [%d] PhysicalDrive%lu | %.2f GB | %s %s | Serial: %s (USB VALIDA)\n",
                   usbCount + 1, (unsigned long)d.diskNumber, gb,
                   d.vendor[0] ? d.vendor : "Generico",
                   d.product[0] ? d.product : "USB",
                   d.serial[0] ? d.serial : "N/A");
            usbCount++;
        } else {
            printf(" [X] PhysicalDrive%lu | %.2f GB | %s %s (RECHAZADO: %s)\n",
                   (unsigned long)d.diskNumber, gb,
                   d.vendor[0] ? d.vendor : "",
                   d.product[0] ? d.product : "Disco",
                   d.isSystemDisk ? "Disco del sistema" : "No es USB valida");
        }
    }
    printf("-------------------------------------------------------------------------\n");

    if (usbCount == 0) {
        fprintf(stderr, "[ERROR] No hay ninguna USB conectada.\n");
        return 1;
    }

    int choice = 0;
    printf("\nSelecciona el numero de la USB [1-%d] (0 para cancelar): ", usbCount);
    if (scanf("%d", &choice) != 1 || choice == 0) {
        printf("Cancelado.\n");
        return 0;
    }
    if (choice < 1 || choice > usbCount) {
        fprintf(stderr, "[ERROR] Destino no valido.\n");
        return 1;
    }

    // limpiar el enter que deja el scanf
    int ch;
    while ((ch = getchar()) != '\n' && ch != EOF) {}

    DiskInfo target = usbList[choice - 1];
    // revisamos otra vez por si acaso
    if (!is_valid_target_usb(&target)) {
        fprintf(stderr, "[ERROR] El disco elegido no es una USB valida.\n");
        return 1;
    }

    double gb = (double)target.sizeBytes / (1024.0 * 1024.0 * 1024.0);
    printf("\nADVERTENCIA: SE BORRARAN TODOS LOS DATOS DEL SIGUIENTE DISPOSITIVO:\n");
    printf("  Identificador : \\\\.\\PhysicalDrive%lu\n", (unsigned long)target.diskNumber);
    printf("  Modelo        : %s %s\n", target.vendor, target.product);
    printf("  Serial        : %s\n", target.serial[0] ? target.serial : "N/A");
    printf("  Capacidad     : %.2f GB (%llu bytes)\n", gb, (unsigned long long)target.sizeBytes);
    printf("  Archivo UEFI  : %ls\n\n", srcEfi);

    char confirm[32] = {0};
    printf("Escribe exactamente CONFIRMAR para sobrescribir la USB: ");
    if (!fgets(confirm, sizeof(confirm), stdin)) {
        fprintf(stderr, "[ERROR] Lectura cancelada.\n");
        return 1;
    }
    trim_spaces(confirm);
    if (strcmp(confirm, "CONFIRMAR") != 0) {
        printf("No escribiste CONFIRMAR, no se hizo nada.\n");
        return 0;
    }

    printf("\nIniciando preparacion de la USB...\n");
    if (!preparar_disco(&target, efi, efiSize)) {
        fprintf(stderr, "[ERROR] No se pudo preparar la USB.\n");
        free(efi);
        return 1;
    }
    free(efi);

    printf("\nUSB lista!\n");
    printf("Se escribio EFI\\BOOT\\BOOTX64.EFI en la particion FAT32.\n");
    printf("Recuerda desactivar Secure Boot para que arranque.\n");
    return 0;
}
