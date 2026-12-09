#define _WIN32_WINNT 0x0601
#include <windows.h>
#include <winioctl.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>

#ifdef _MSC_VER
#pragma comment(lib, "advapi32.lib")
#endif

#define MAX_DRIVES           16
#define MAX_LOCKED_VOLUMES   16
#define SECTOR_SIZE          512ULL
#define PART_START_LBA       2048ULL            /* 1 MiB de alineacion */
#define MIN_USB_BYTES        (64ULL * 1024ULL * 1024ULL) /* Minimo 64 MB para FAT32 */
#define IO_CHUNK_BYTES       (64ULL * 1024ULL)  /* 64 KB (multiplo de 512) */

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

/* --- Utilidades de consola y manejo de errores --- */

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

/* --- Identificacion del disco del sistema y enumeracion de USB --- */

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

    /* Geometria y capacidad */
    DISK_GEOMETRY_EX geom = {0};
    DWORD bytesRet = 0;
    if (!DeviceIoControl(hDisk, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX,
                         NULL, 0, &geom, sizeof(geom), &bytesRet, NULL)) {
        CloseHandle(hDisk);
        return false;
    }
    out->sizeBytes = (uint64_t)geom.DiskSize.QuadPart;
    out->bytesPerSector = geom.Geometry.BytesPerSector;

    /* Propiedades del dispositivo (BusType, Vendor, Product, Serial) */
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

static bool is_valid_target_usb(const DiskInfo *d) {
    if (d->isSystemDisk) return false;
    if (d->busType != BusTypeUsb) return false;
    if (d->sizeBytes < MIN_USB_BYTES) return false;
    if (d->bytesPerSector != SECTOR_SIZE) return false;
    return true;
}

/* --- Bloqueo y desmontaje de volumenes previos --- */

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
            lockedHandles[count++] = hVol; /* Mantener abierto hasta terminar escritura */
        } else {
            CloseHandle(hVol);
        }
    } while (FindNextVolumeW(hFind, volName, MAX_PATH));

    FindVolumeClose(hFind);
    return count;
}

/* --- Escritura segura en disco fisico --- */

static bool write_all_at(HANDLE hDisk, uint64_t byteOffset, const void *buf, DWORD len) {
    LARGE_INTEGER li;
    li.QuadPart = (LONGLONG)byteOffset;
    if (!SetFilePointerEx(hDisk, li, NULL, FILE_BEGIN)) {
        print_win32_error("SetFilePointerEx fallo al posicionar en el disco", GetLastError());
        return false;
    }
    DWORD written = 0;
    if (!WriteFile(hDisk, buf, len, &written, NULL) || written != len) {
        print_win32_error("WriteFile fallo (posible desconexion o error de E/S)", GetLastError());
        return false;
    }
    return true;
}

static uint8_t choose_sectors_per_cluster(uint64_t partSectors) {
    uint64_t partMB = (partSectors * SECTOR_SIZE) / (1024ULL * 1024ULL);
    if (partMB < 260)   return 1;   /* 512 B */
    if (partMB < 512)   return 2;   /* 1 KB */
    if (partMB < 8192)  return 8;   /* 4 KB */
    if (partMB < 16384) return 16;  /* 8 KB */
    if (partMB < 32768) return 32;  /* 16 KB */
    return 64;                      /* 32 KB */
}

static bool partition_and_format_fat32(const DiskInfo *disk) {
    HANDLE locked[MAX_LOCKED_VOLUMES] = {0};
    int lockedCount = 0;
    HANDLE hDisk = INVALID_HANDLE_VALUE;
    BYTE *zeroBuf = NULL;
    bool ok = false;

    draw_progress("Desmontando volumenes previos...", 5);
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

    /* 1. Inicializar tabla MBR */
    draw_progress("Creando tabla de particiones MBR...", 12);
    CREATE_DISK cd = {0};
    cd.PartitionStyle = PARTITION_STYLE_MBR;
    cd.Mbr.Signature  = GetTickCount() ^ 0x5A5A1234UL;
    DWORD bytesRet = 0;
    if (!DeviceIoControl(hDisk, IOCTL_DISK_CREATE_DISK, &cd, sizeof(cd), NULL, 0, &bytesRet, NULL)) {
        print_win32_error("IOCTL_DISK_CREATE_DISK fallo", GetLastError());
        goto cleanup;
    }

    /* 2. Calcular tamano de particion FAT32 (tope practico de 2 TB para MBR/FAT32) */
    uint64_t totalDiskSectors = disk->sizeBytes / SECTOR_SIZE;
    if (totalDiskSectors <= PART_START_LBA + 131072ULL) {
        fprintf(stderr, "\n[ERROR] Capacidad insuficiente en la USB para crear particion FAT32.\n");
        goto cleanup;
    }
    uint64_t partSectors64 = totalDiskSectors - PART_START_LBA;
    if (partSectors64 > 0xFFFFFFFFULL) {
        partSectors64 = 0xFFFFFF00ULL;
    }
    uint32_t totSec32 = (uint32_t)partSectors64;

    /* 3. Crear 1 particion primaria FAT32 LBA (0x0C) */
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
    p->Mbr.PartitionType              = PARTITION_FAT32_XINT13; /* 0x0C */
    p->Mbr.BootIndicator              = TRUE;
    p->Mbr.RecognizedPartition        = TRUE;
    p->Mbr.HiddenSectors              = (DWORD)PART_START_LBA;

    if (!DeviceIoControl(hDisk, IOCTL_DISK_SET_DRIVE_LAYOUT_EX,
                         &layout, sizeof(layout), NULL, 0, &bytesRet, NULL)) {
        print_win32_error("IOCTL_DISK_SET_DRIVE_LAYOUT_EX fallo", GetLastError());
        goto cleanup;
    }

    /* 4. Construir estructuras FAT32 (VBR + FSInfo) */
    draw_progress("Formateando particion en FAT32...", 20);
    uint8_t  secPerClus = choose_sectors_per_cluster(totSec32);
    uint16_t rsvdSecCnt = 32;
    uint8_t  numFATs    = 2;

    uint64_t tmpVal1 = (uint64_t)totSec32 - rsvdSecCnt;
    uint64_t tmpVal2 = (256ULL * secPerClus + numFATs) / 2ULL;
    uint32_t fatSz32 = (uint32_t)((tmpVal1 + tmpVal2 - 1ULL) / tmpVal2);

    uint32_t dataSec = totSec32 - rsvdSecCnt - (numFATs * fatSz32);
    uint32_t countOfClusters = dataSec / secPerClus;
    if (countOfClusters < 65525U) {
        fprintf(stderr, "\n[ERROR] La particion no alcanza el minimo de clusters para FAT32.\n");
        goto cleanup;
    }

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
    *(uint32_t *)(vbr + 44) = 2;    /* RootClus */
    *(uint16_t *)(vbr + 48) = 1;    /* FSInfo */
    *(uint16_t *)(vbr + 50) = 6;    /* BkBootSec */
    vbr[64] = 0x80;
    vbr[66] = 0x29;
    *(uint32_t *)(vbr + 67) = GetTickCount() ^ 0xCAFEBABEUL;
    memcpy(vbr + 71, "UEFI_BOOT  ", 11);
    memcpy(vbr + 82, "FAT32   ", 8);
    vbr[510] = 0x55; vbr[511] = 0xAA;

    BYTE fsinfo[512] = {0};
    *(uint32_t *)(fsinfo + 0)   = 0x41615252UL;
    *(uint32_t *)(fsinfo + 484) = 0x61417272UL;
    *(uint32_t *)(fsinfo + 488) = countOfClusters - 1U;
    *(uint32_t *)(fsinfo + 492) = 3U;
    fsinfo[510] = 0x55; fsinfo[511] = 0xAA;

    uint64_t partBase = PART_START_LBA * SECTOR_SIZE;

    /* Limpiar area reservada (32 sectores) */
    zeroBuf = (BYTE *)calloc(1, IO_CHUNK_BYTES);
    if (!zeroBuf) {
        fprintf(stderr, "\n[ERROR] Sin memoria disponible.\n");
        goto cleanup;
    }
    if (!write_all_at(hDisk, partBase, zeroBuf, (DWORD)(rsvdSecCnt * SECTOR_SIZE))) goto cleanup;

    /* Escribir VBR, FSInfo y copias de respaldo (sectores 0, 1, 6, 7) */
    if (!write_all_at(hDisk, partBase + 0 * SECTOR_SIZE, vbr,    512)) goto cleanup;
    if (!write_all_at(hDisk, partBase + 1 * SECTOR_SIZE, fsinfo, 512)) goto cleanup;
    if (!write_all_at(hDisk, partBase + 6 * SECTOR_SIZE, vbr,    512)) goto cleanup;
    if (!write_all_at(hDisk, partBase + 7 * SECTOR_SIZE, fsinfo, 512)) goto cleanup;

    /* 5. Escribir FAT1 y FAT2 (entradas iniciales + limpieza en bloques) */
    uint64_t totalFatSectors = (uint64_t)numFATs * fatSz32;
    uint64_t writtenFatSectors = 0;

    BYTE firstFatSec[512] = {0};
    *(uint32_t *)(firstFatSec + 0) = 0x0FFFFFF8UL;
    *(uint32_t *)(firstFatSec + 4) = 0x0FFFFFFFUL;
    *(uint32_t *)(firstFatSec + 8) = 0x0FFFFFFFUL; /* Cluster 2 (raiz) EOC */

    for (uint8_t f = 0; f < numFATs; f++) {
        uint64_t fatStartSec = PART_START_LBA + rsvdSecCnt + ((uint64_t)f * fatSz32);
        if (!write_all_at(hDisk, fatStartSec * SECTOR_SIZE, firstFatSec, 512)) goto cleanup;
        writtenFatSectors++;

        uint32_t rem = fatSz32 - 1;
        uint64_t curSec = fatStartSec + 1;
        while (rem > 0) {
            uint32_t chunkSecs = (uint32_t)(IO_CHUNK_BYTES / SECTOR_SIZE);
            if (chunkSecs > rem) chunkSecs = rem;
            if (!write_all_at(hDisk, curSec * SECTOR_SIZE, zeroBuf, chunkSecs * (DWORD)SECTOR_SIZE)) {
                goto cleanup;
            }
            curSec += chunkSecs;
            rem -= chunkSecs;
            writtenFatSectors += chunkSecs;

            int pct = 20 + (int)((writtenFatSectors * 45ULL) / totalFatSectors);
            draw_progress("Escribiendo tablas FAT32...", pct);
        }
    }

    /* 6. Limpiar cluster del directorio raiz (Cluster 2) */
    uint64_t rootSec = PART_START_LBA + rsvdSecCnt + totalFatSectors;
    if (!write_all_at(hDisk, rootSec * SECTOR_SIZE, zeroBuf, (DWORD)(secPerClus * SECTOR_SIZE))) {
        goto cleanup;
    }

    if (!FlushFileBuffers(hDisk)) {
        print_win32_error("FlushFileBuffers fallo al sincronizar el formato FAT32", GetLastError());
        goto cleanup;
    }

    /* Soltar handles de volumenes viejos para que Windows monte el nuevo FAT32 */
    for (int i = 0; i < lockedCount; i++) {
        CloseHandle(locked[i]);
        locked[i] = NULL;
    }
    lockedCount = 0;

    DeviceIoControl(hDisk, IOCTL_DISK_UPDATE_PROPERTIES, NULL, 0, NULL, 0, &bytesRet, NULL);
    ok = true;

cleanup:
    free(zeroBuf);
    for (int i = 0; i < lockedCount; i++) {
        if (locked[i]) CloseHandle(locked[i]);
    }
    if (hDisk != INVALID_HANDLE_VALUE) CloseHandle(hDisk);
    return ok;
}

/* --- Localizar el nuevo volumen montado y copiar BOOTX64.EFI --- */

static bool wait_for_volume_guid(DWORD targetDisk, wchar_t outVolGuid[MAX_PATH]) {
    for (int attempt = 0; attempt < 30; attempt++) {
        wchar_t volName[MAX_PATH] = {0};
        HANDLE hFind = FindFirstVolumeW(volName, MAX_PATH);
        if (hFind != INVALID_HANDLE_VALUE) {
            do {
                size_t len = wcslen(volName);
                if (len == 0) continue;

                wchar_t volOpen[MAX_PATH];
                wcsncpy(volOpen, volName, MAX_PATH - 1);
                volOpen[MAX_PATH - 1] = L'\0';
                if (volOpen[len - 1] == L'\\') volOpen[len - 1] = L'\0';

                HANDLE hVol = CreateFileW(volOpen, 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                          NULL, OPEN_EXISTING, 0, NULL);
                if (hVol != INVALID_HANDLE_VALUE) {
                    BYTE extBuf[sizeof(VOLUME_DISK_EXTENTS) + 8 * sizeof(DISK_EXTENT)] = {0};
                    DWORD bytesRet = 0;
                    if (DeviceIoControl(hVol, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS,
                                        NULL, 0, extBuf, sizeof(extBuf), &bytesRet, NULL)) {
                        VOLUME_DISK_EXTENTS *ext = (VOLUME_DISK_EXTENTS *)extBuf;
                        for (DWORD i = 0; i < ext->NumberOfDiskExtents; i++) {
                            if (ext->Extents[i].DiskNumber == targetDisk) {
                                /* Verificar que el sistema de archivos ya responde */
                                wchar_t fsName[32] = {0};
                                if (GetVolumeInformationW(volName, NULL, 0, NULL, NULL, NULL, fsName, 32)) {
                                    wcsncpy(outVolGuid, volName, MAX_PATH - 1);
                                    outVolGuid[MAX_PATH - 1] = L'\0';
                                    CloseHandle(hVol);
                                    FindVolumeClose(hFind);
                                    return true;
                                }
                            }
                        }
                    }
                    CloseHandle(hVol);
                }
            } while (FindNextVolumeW(hFind, volName, MAX_PATH));
            FindVolumeClose(hFind);
        }
        Sleep(500);
    }
    return false;
}

static bool copy_and_verify_efi(const wchar_t *srcPath, const wchar_t *volGuid, DWORD targetDisk) {
    wchar_t dirEfi[MAX_PATH], dirBoot[MAX_PATH], dstPath[MAX_PATH];
    swprintf(dirEfi,  MAX_PATH, L"%sEFI", volGuid);
    swprintf(dirBoot, MAX_PATH, L"%sEFI\\BOOT", volGuid);
    swprintf(dstPath, MAX_PATH, L"%sEFI\\BOOT\\BOOTX64.EFI", volGuid);

    if (!CreateDirectoryW(dirEfi, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) {
        print_win32_error("No se pudo crear la carpeta EFI en la USB", GetLastError());
        return false;
    }
    if (!CreateDirectoryW(dirBoot, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) {
        print_win32_error("No se pudo crear la carpeta EFI\\BOOT en la USB", GetLastError());
        return false;
    }

    HANDLE hSrc = CreateFileW(srcPath, GENERIC_READ, FILE_SHARE_READ,
                              NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hSrc == INVALID_HANDLE_VALUE) {
        print_win32_error("No se encontro el archivo fuente BOOTX64.EFI", GetLastError());
        return false;
    }

    LARGE_INTEGER srcSize = {0};
    if (!GetFileSizeEx(hSrc, &srcSize) || srcSize.QuadPart <= 0) {
        print_win32_error("Archivo fuente BOOTX64.EFI vacio o invalido", GetLastError());
        CloseHandle(hSrc);
        return false;
    }

    HANDLE hDst = CreateFileW(dstPath, GENERIC_WRITE, 0,
                              NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hDst == INVALID_HANDLE_VALUE) {
        print_win32_error("No se pudo crear BOOTX64.EFI en la USB", GetLastError());
        CloseHandle(hSrc);
        return false;
    }

    BYTE buf[16384];
    DWORD bytesRead = 0, bytesWritten = 0;
    LONGLONG totalCopied = 0;
    bool ok = true;

    while (ReadFile(hSrc, buf, sizeof(buf), &bytesRead, NULL) && bytesRead > 0) {
        if (!WriteFile(hDst, buf, bytesRead, &bytesWritten, NULL) || bytesWritten != bytesRead) {
            print_win32_error("Fallo al escribir BOOTX64.EFI en la USB", GetLastError());
            ok = false;
            break;
        }
        totalCopied += bytesWritten;
        int pct = 75 + (int)((totalCopied * 15LL) / srcSize.QuadPart);
        draw_progress("Copiando EFI\\BOOT\\BOOTX64.EFI...", pct);
    }

    if (ok && !FlushFileBuffers(hDst)) {
        print_win32_error("FlushFileBuffers fallo al vaciar BOOTX64.EFI a la USB", GetLastError());
        ok = false;
    }

    CloseHandle(hDst);
    if (!ok) {
        CloseHandle(hSrc);
        return false;
    }

    /* --- Verificacion 1: comparacion byte a byte de BOOTX64.EFI --- */
    draw_progress("Verificando integridad de BOOTX64.EFI...", 92);
    SetFilePointer(hSrc, 0, NULL, FILE_BEGIN);

    HANDLE hVerify = CreateFileW(dstPath, GENERIC_READ, FILE_SHARE_READ,
                                 NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (hVerify == INVALID_HANDLE_VALUE) {
        print_win32_error("No se pudo reabrir BOOTX64.EFI para verificacion", GetLastError());
        CloseHandle(hSrc);
        return false;
    }

    LARGE_INTEGER dstSize = {0};
    if (!GetFileSizeEx(hVerify, &dstSize) || dstSize.QuadPart != srcSize.QuadPart) {
        fprintf(stderr, "\n[ERROR] Verificacion fallida: el tamano escrito no coincide.\n");
        CloseHandle(hVerify);
        CloseHandle(hSrc);
        return false;
    }

    BYTE bufA[16384], bufB[16384];
    DWORD rA = 0, rB = 0;
    while (ReadFile(hSrc, bufA, sizeof(bufA), &rA, NULL) && rA > 0) {
        if (!ReadFile(hVerify, bufB, rA, &rB, NULL) || rB != rA || memcmp(bufA, bufB, rA) != 0) {
            fprintf(stderr, "\n[ERROR] Verificacion fallida: los bytes escritos difieren del original.\n");
            CloseHandle(hVerify);
            CloseHandle(hSrc);
            return false;
        }
    }
    CloseHandle(hVerify);
    CloseHandle(hSrc);

    /* --- Verificacion 2: firma MBR y VBR FAT32 en disco fisico --- */
    draw_progress("Verificando estructura MBR y FAT32...", 97);
    wchar_t diskPath[64];
    swprintf(diskPath, 64, L"\\\\.\\PhysicalDrive%lu", (unsigned long)targetDisk);
    HANDLE hDisk = CreateFileW(diskPath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               NULL, OPEN_EXISTING, 0, NULL);
    if (hDisk == INVALID_HANDLE_VALUE) {
        print_win32_error("No se pudo abrir la USB para verificar el sector de arranque", GetLastError());
        return false;
    }

    BYTE sec[512] = {0};
    DWORD rd = 0;
    bool structOk = false;
    if (ReadFile(hDisk, sec, 512, &rd, NULL) && rd == 512 && sec[510] == 0x55 && sec[511] == 0xAA) {
        LARGE_INTEGER off;
        off.QuadPart = (LONGLONG)(PART_START_LBA * SECTOR_SIZE);
        if (SetFilePointerEx(hDisk, off, NULL, FILE_BEGIN) &&
            ReadFile(hDisk, sec, 512, &rd, NULL) && rd == 512 &&
            sec[510] == 0x55 && sec[511] == 0xAA &&
            memcmp(sec + 82, "FAT32   ", 8) == 0) {
            structOk = true;
        }
    }
    CloseHandle(hDisk);

    if (!structOk) {
        fprintf(stderr, "\n[ERROR] Verificacion fallida: firma MBR o encabezado FAT32 invalido.\n");
        return false;
    }

    draw_progress("Preparacion y verificacion completas", 100);
    printf("\n");
    return true;
}

/* --- Programa principal --- */

int main(int argc, char *argv[]) {
    printf("=== PREPARADOR DE USB BOOTEABLE UEFI (Win32 API) ===\n\n");

    if (!is_running_as_admin()) {
        fprintf(stderr, "[ERROR] Permisos insuficientes. Ejecuta esta herramienta como Administrador.\n");
        return 1;
    }

    /* Ruta al ejecutable UEFI (por defecto esp\EFI\BOOT\BOOTX64.EFI) */
    wchar_t srcEfi[MAX_PATH] = L"esp\\EFI\\BOOT\\BOOTX64.EFI";
    if (argc >= 2) {
        MultiByteToWideChar(CP_UTF8, 0, argv[1], -1, srcEfi, MAX_PATH);
    }

    DWORD attr = GetFileAttributesW(srcEfi);
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY)) {
        fprintf(stderr, "[ERROR] No se encontro el archivo fuente '%ls'.\n", srcEfi);
        fprintf(stderr, "        Ejecuta desde Proyecto3/ o pasa la ruta como argumento.\n");
        return 1;
    }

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
        fprintf(stderr, "[ERROR] No se encontro ninguna memoria USB valida conectada.\n");
        return 1;
    }

    int choice = 0;
    printf("\nSelecciona el numero de la USB [1-%d] (0 para cancelar): ", usbCount);
    if (scanf("%d", &choice) != 1 || choice == 0) {
        printf("Operacion cancelada por el usuario.\n");
        return 0;
    }
    if (choice < 1 || choice > usbCount) {
        fprintf(stderr, "[ERROR] Destino no valido.\n");
        return 1;
    }

    /* Limpiar buffer de entrada */
    int ch;
    while ((ch = getchar()) != '\n' && ch != EOF) {}

    DiskInfo target = usbList[choice - 1];
    /* Doble verificacion de seguridad antes de confirmar */
    if (!is_valid_target_usb(&target)) {
        fprintf(stderr, "[ERROR] Bloqueo de seguridad: el destino seleccionado no es una USB valida.\n");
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
        printf("Confirmacion incorrecta. No se realizo ningun cambio.\n");
        return 0;
    }

    printf("\nIniciando preparacion de la USB...\n");
    if (!partition_and_format_fat32(&target)) {
        fprintf(stderr, "[FALLO] La preparacion fue interrumpida durante el particionado/formateo.\n");
        return 1;
    }

    draw_progress("Esperando montaje del volumen FAT32...", 70);
    wchar_t volGuid[MAX_PATH] = {0};
    if (!wait_for_volume_guid(target.diskNumber, volGuid)) {
        fprintf(stderr, "\n[ERROR] Windows no monto el volumen FAT32 a tiempo.\n");
        return 1;
    }

    if (!copy_and_verify_efi(srcEfi, volGuid, target.diskNumber)) {
        fprintf(stderr, "[FALLO] Error al copiar o verificar el programa de arranque.\n");
        return 1;
    }

    printf("\n[EXITO] USB lista y verificada.\n");
    printf("        Estructura creada: EFI\\BOOT\\BOOTX64.EFI en particion FAT32.\n");
    printf("        Nota: En equipos fisicos, desactiva Secure Boot solo si es un equipo propio.\n");
    return 0;
}
