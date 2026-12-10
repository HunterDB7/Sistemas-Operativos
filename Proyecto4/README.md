# Preparador de medios USB booteables

Instalar dependencias:

```bash
sudo apt update
sudo apt install -y build-essential libncurses-dev dosfstools ntfs-3g grub-pc-bin
```

Compilar:

```bash
make
```

Ejecutar:

```bash
sudo ./preparador
```
