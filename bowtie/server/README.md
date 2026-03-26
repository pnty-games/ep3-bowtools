# Bowtie

## Client

### Building Client w/BC++ 3.1

`bcc -ml -I[Borland C++ Include] -L[Borland C++ Libraries] -I[WATTCP Include] bowtie.c [wattcp library, generally wattcplg.lib]`

i.e.,
`bcc -ml -ID:\borlandc\include -LD:\borlandc\lib -ID:\wattcp\include bowtie.c D:\wattcp\lib\wattcplg.lib`

## Server

### Configuration

In addition to which port the server uses, `bowtie.conf` contains the repo locations and names.
For example:

```
port = 7700

[vga]
path = /home/darryl/projects/vga
```

The root of the git repo should contain a folder called `mount.` This is the actual folder that data from the DOS client will be sync'd to, leaving our root folder free for git / doc files