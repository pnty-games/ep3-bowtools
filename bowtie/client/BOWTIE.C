/*
 * BOWTIE - Bow's Tie to the Outside World
 * DOS file sync client using WATTCP
 *
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dos.h>
#include <dir.h>
#include <io.h>
#include <fcntl.h>
#include <sys\stat.h>

/* WATTCP headers */
#include <tcp.h>

/* --- Protocol Constants --- */

#define CMD_PUSH      0x01
#define CMD_COMMIT    0x02
#define CMD_GET       0x03
#define CMD_PULL      0x04
#define CMD_STATUS    0x05
#define CMD_LIST      0x06
#define CMD_GIT_PUSH  0x07
#define CMD_GIT_PULL  0x08

#define RESP_OK         0x01
#define RESP_ERROR      0x02
#define RESP_FILE_DATA  0x03
#define RESP_FILE_LIST  0x04

#define MAX_FILENAME  128
#define MAX_MESSAGE   256
#define MAX_PATH_LEN  200
#define FILE_BUF_SIZE 4096
#define MAX_IGNORE    64

/* --- Globals --- */

static tcp_Socket sock;
static char server_host[64];
static unsigned short server_port = 7700;
static char repo_name[32];
static char root_path[MAX_PATH_LEN];
static int connected = 0;

/* Ignore list */
static char ignore_exts[MAX_IGNORE][8];    /* *.EXT patterns */
static char ignore_names[MAX_IGNORE][13];  /* bare filenames */
static char ignore_paths[MAX_IGNORE][MAX_PATH_LEN]; /* \relative paths */
static int num_ignore_exts = 0;
static int num_ignore_names = 0;
static int num_ignore_paths = 0;

/* --- Network Helpers --- */

/*
 * Write exactly n bytes to the socket.
 * WATTCP's sock_write may not send everything at once.
 */
int net_send(void far *buf, int len) {
		int sent = 0;
		int n;
		while (sent < len) {
				tcp_tick(&sock);
				n = sock_write(&sock, (char far *)buf + sent, len - sent);
				if (n < 0) return -1;
				sent += n;
		}
		return sent;
}

/*
 * Read exactly n bytes from the socket.
 * Blocks until all bytes received or error.
 */
int net_recv(void far *buf, int len) {
		int got = 0;
		int n;
		while (got < len) {
				tcp_tick(&sock);
				n = sock_fastread(&sock, (char far *)buf + got, len - got);
				if (n < 0) return -1;
				if (n == 0) {
						/* No data yet, keep ticking */
						if (!tcp_tick(&sock)) return -1;
						continue;
				}
				got += n;
		}
		return got;
}

/*
 * Send a single byte (command)
 */
int net_send_byte(unsigned char b) {
		return net_send(&b, 1);
}

/*
 * Send a 16-bit value in network byte order (big endian)
 */
int net_send_u16(unsigned short val) {
		unsigned char buf[2];
		buf[0] = (val >> 8) & 0xFF;
		buf[1] = val & 0xFF;
		return net_send(buf, 2);
}

/*
 * Send a 32-bit value in network byte order
 */
int net_send_u32(unsigned long val) {
		unsigned char buf[4];
		buf[0] = (val >> 24) & 0xFF;
		buf[1] = (val >> 16) & 0xFF;
		buf[2] = (val >> 8) & 0xFF;
		buf[3] = val & 0xFF;
		return net_send(buf, 4);
}

/*
 * Read a single byte
 */
int net_recv_byte(unsigned char *b) {
		return net_recv(b, 1);
}

/*
 * Read a 16-bit value from network byte order
 */
int net_recv_u16(unsigned short *val) {
		unsigned char buf[2];
		if (net_recv(buf, 2) < 0) return -1;
		*val = ((unsigned short)buf[0] << 8) | buf[1];
		return 0;
}

/*
 * Read a 32-bit value from network byte order
 */
int net_recv_u32(unsigned long *val) {
		unsigned char buf[4];
		if (net_recv(buf, 4) < 0) return -1;
		*val = ((unsigned long)buf[0] << 24) |
					 ((unsigned long)buf[1] << 16) |
					 ((unsigned long)buf[2] << 8) |
					 (unsigned long)buf[3];
		return 0;
}

/* --- Response Reading --- */

/*
 * Read an OK or ERROR response. Prints the message.
 * Returns 1 for OK, 0 for ERROR, -1 for network error.
 */
int read_ok_error(void) {
		unsigned char resp;
		unsigned short msg_len;
		char msg[MAX_MESSAGE];

		if (net_recv_byte(&resp) < 0) return -1;

		if (resp == RESP_OK || resp == RESP_ERROR) {
				if (net_recv_u16(&msg_len) < 0) return -1;
				if (msg_len >= MAX_MESSAGE) msg_len = MAX_MESSAGE - 1;
				if (net_recv(msg, msg_len) < 0) return -1;
				msg[msg_len] = '\0';

				if (resp == RESP_OK) {
						printf("  OK: %s\n", msg);
						return 1;
				} else {
						printf("  ERROR: %s\n", msg);
						return 0;
				}
		}

		printf("  Unexpected response: 0x%02X\n", resp);
		return -1;
}

/*
 * Read a FILE_DATA response. Saves the file to disk.
 * Returns 1 on success, 0 on error.
 */
int read_file_data(void) {
		unsigned char resp;
		unsigned char name_len;
		unsigned long file_size;
		char filename[MAX_FILENAME];
		char filepath[MAX_PATH_LEN];
		char buf[FILE_BUF_SIZE];
		unsigned long remaining;
		int chunk;
		FILE *fp;

		if (net_recv_byte(&resp) < 0) return 0;

		if (resp == RESP_ERROR) {
				unsigned short msg_len;
				char msg[MAX_MESSAGE];
				if (net_recv_u16(&msg_len) < 0) return 0;
				if (msg_len >= MAX_MESSAGE) msg_len = MAX_MESSAGE - 1;
				if (net_recv(msg, msg_len) < 0) return 0;
				msg[msg_len] = '\0';
				printf("  ERROR: %s\n", msg);
				return 0;
		}

		if (resp != RESP_FILE_DATA) {
				printf("  Unexpected response: 0x%02X\n", resp);
				return 0;
		}

		if (net_recv_byte(&name_len) < 0) return 0;
		if (net_recv_u32(&file_size) < 0) return 0;
		if (net_recv(filename, name_len) < 0) return 0;
		filename[name_len] = '\0';

		/* Build full path */
		sprintf(filepath, "%s\\%s", root_path, filename);

		/* Convert forward slashes to backslashes */
		{
				char *p = filepath;
				while (*p) {
						if (*p == '/') *p = '\\';
						p++;
				}
		}

		/* TODO: create subdirectories if needed */

		fp = fopen(filepath, "wb");
		if (!fp) {
				printf("  Can't write: %s\n", filepath);
				/* Still need to drain the data from socket */
				remaining = file_size;
				while (remaining > 0) {
						chunk = remaining > FILE_BUF_SIZE ? FILE_BUF_SIZE : (int)remaining;
						if (net_recv(buf, chunk) < 0) return 0;
						remaining -= chunk;
				}
				return 0;
		}

		remaining = file_size;
		while (remaining > 0) {
				chunk = remaining > FILE_BUF_SIZE ? FILE_BUF_SIZE : (int)remaining;
				if (net_recv(buf, chunk) < 0) { fclose(fp); return 0; }
				fwrite(buf, 1, chunk, fp);
				remaining -= chunk;
		}

		fclose(fp);
		printf("  Got: %s (%lu bytes)\n", filename, file_size);
		return 1;
}

/*
 * Read a FILE_LIST response. Prints the list.
 * Returns the count.
 */
int read_file_list(void) {
		unsigned char resp;
		unsigned short count;
		unsigned char name_len;
		char filename[MAX_FILENAME];
		int i;

		if (net_recv_byte(&resp) < 0) return -1;

		if (resp != RESP_FILE_LIST) {
				printf("  Unexpected response: 0x%02X\n", resp);
				return -1;
		}

		if (net_recv_u16(&count) < 0) return -1;

		if (count == 0) {
				printf("  (none)\n");
				return 0;
		}

		for (i = 0; i < count; i++) {
				if (net_recv_byte(&name_len) < 0) return -1;
				if (net_recv(filename, name_len) < 0) return -1;
				filename[name_len] = '\0';
				printf("  %s\n", filename);
		}

		return count;
}

/* --- Config File --- */

/*
 * Load BOWTIE.CFG from the directory bowtie is run from.
 * Format: KEY=VALUE, one per line.
 * Supported: HOST, PORT, REPO
 */
void load_config(void) {
		char path[MAX_PATH_LEN];
		char line[128];
		char *eq;
		FILE *fp;
		int len;

		sprintf(path, "%s\\BOWTIE.CFG", root_path);
		fp = fopen(path, "r");
		if (!fp) return;

		printf("Loading config: %s\n", path);

		while (fgets(line, sizeof(line), fp)) {
				/* Strip newline/carriage return */
				len = strlen(line);
				while (len > 0 && (line[len-1] == '\n' || line[len-1] == '\r'))
						line[--len] = '\0';

				if (len == 0 || line[0] == '#') continue;

				eq = strchr(line, '=');
				if (!eq) continue;

				*eq = '\0';
				strupr(line);

				if (strcmp(line, "HOST") == 0) {
						strncpy(server_host, eq + 1, 63);
						server_host[63] = '\0';
				} else if (strcmp(line, "PORT") == 0) {
						server_port = (unsigned short)atoi(eq + 1);
				} else if (strcmp(line, "REPO") == 0) {
						strncpy(repo_name, eq + 1, 31);
						repo_name[31] = '\0';
				}
		}

		fclose(fp);
}

/* --- Ignore System --- */

/*
 * Load BOWTIE.IGN from root path.
 * Lines starting with *. = extension ignore
 * Lines starting with \ = path ignore
 * Anything else = filename ignore
 */
void load_ignore(void) {
		char path[MAX_PATH_LEN];
		char line[MAX_PATH_LEN];
		FILE *fp;
		int len;

		sprintf(path, "%s\\BOWTIE.IGN", root_path);
		fp = fopen(path, "r");
		if (!fp) return;

		while (fgets(line, sizeof(line), fp)) {
				/* Strip newline/carriage return */
				len = strlen(line);
				while (len > 0 && (line[len-1] == '\n' || line[len-1] == '\r'))
						line[--len] = '\0';

				if (len == 0) continue;

				if (line[0] == '*' && line[1] == '.') {
						/* Extension pattern */
						if (num_ignore_exts < MAX_IGNORE) {
								strncpy(ignore_exts[num_ignore_exts], &line[1], 7);
								ignore_exts[num_ignore_exts][7] = '\0';
								strupr(ignore_exts[num_ignore_exts]);
								num_ignore_exts++;
						}
				} else if (line[0] == '\\') {
						/* Path pattern */
						if (num_ignore_paths < MAX_IGNORE) {
								strncpy(ignore_paths[num_ignore_paths], &line[1], MAX_PATH_LEN - 1);
								strupr(ignore_paths[num_ignore_paths]);
								num_ignore_paths++;
						}
				} else {
						/* Filename pattern */
						if (num_ignore_names < MAX_IGNORE) {
								strncpy(ignore_names[num_ignore_names], line, 12);
								ignore_names[num_ignore_names][12] = '\0';
								strupr(ignore_names[num_ignore_names]);
								num_ignore_names++;
						}
				}
		}

		fclose(fp);
		printf("Loaded %d ignore rules\n",
				num_ignore_exts + num_ignore_names + num_ignore_paths);
}

/*
 * Check if a file should be ignored.
 * rel_path is relative to root (e.g., "SRC\MAIN.CPP")
 */
int is_ignored(const char *rel_path, const char *filename) {
		char upper_name[14];
		char upper_path[MAX_PATH_LEN];
		char *dot;
		int i;

		/* Always ignore bowtie itself */
    strncpy(upper_name, filename, 13);
    upper_name[13] = '\0';
    strupr(upper_name);
    if (strcmp(upper_name, "BOWTIE.EXE") == 0) return 1;
    if (strcmp(upper_name, "BOWTIE.IGN") == 0) return 1;

    /* Check extension ignores */
    dot = strrchr(upper_name, '.');
    if (dot) {
        for (i = 0; i < num_ignore_exts; i++) {
            if (stricmp(dot, ignore_exts[i]) == 0) return 1;
        }
    }

    /* Check filename ignores */
    for (i = 0; i < num_ignore_names; i++) {
        if (stricmp(upper_name, ignore_names[i]) == 0) return 1;
    }

    /* Check path ignores */
    strncpy(upper_path, rel_path, MAX_PATH_LEN - 1);
    upper_path[MAX_PATH_LEN - 1] = '\0';
    strupr(upper_path);
    for (i = 0; i < num_ignore_paths; i++) {
        /* Check if the path starts with or contains the ignore path */
        if (strstr(upper_path, ignore_paths[i]) != NULL) return 1;
    }

    return 0;
}

/* --- File Discovery --- */

/*
 * Recursively find all files under a directory.
 * Calls callback for each file found that isn't ignored.
 */

typedef void (*file_callback)(const char *rel_path, const char *full_path);

void find_files(const char *dir, const char *rel_dir, file_callback cb) {
    struct ffblk ff;
    char search[MAX_PATH_LEN];
    char full[MAX_PATH_LEN];
		char rel[MAX_PATH_LEN];
    int done;

    /* Find all files in this directory */
    sprintf(search, "%s\\*.*", dir);
    done = findfirst(search, &ff, FA_ARCH | FA_RDONLY);

    while (!done) {
        if (ff.ff_name[0] != '.') {
            sprintf(full, "%s\\%s", dir, ff.ff_name);

            if (rel_dir[0] != '\0')
                sprintf(rel, "%s\\%s", rel_dir, ff.ff_name);
            else
                strcpy(rel, ff.ff_name);

            if (!is_ignored(rel, ff.ff_name)) {
                cb(rel, full);
            }
        }
        done = findnext(&ff);
    }

    /* Recurse into subdirectories */
    sprintf(search, "%s\\*.*", dir);
    done = findfirst(search, &ff, FA_DIREC);

    while (!done) {
        if ((ff.ff_attrib & FA_DIREC) && ff.ff_name[0] != '.') {
            sprintf(full, "%s\\%s", dir, ff.ff_name);

            if (rel_dir[0] != '\0')
                sprintf(rel, "%s\\%s", rel_dir, ff.ff_name);
            else
                strcpy(rel, ff.ff_name);

            /* Check if directory itself is ignored */
            if (!is_ignored(rel, ff.ff_name)) {
                find_files(full, rel, cb);
            }
        }
        done = findnext(&ff);
    }
}

/* --- Commands --- */

int cmd_push_file(const char *rel_path, const char *full_path) {
    FILE *fp;
    unsigned long file_size;
    static char buf[FILE_BUF_SIZE];
    unsigned long remaining;
    int read_bytes;
    int chunk;
    char send_path[MAX_PATH_LEN];
    char *p;
    int name_len;

    fp = fopen(full_path, "rb");
    if (!fp) {
        printf("  Can't open: %s\n", full_path);
        return 0;
    }

    /* Get file size */
    fseek(fp, 0, SEEK_END);
    file_size = ftell(fp);
    fseek(fp, 0, SEEK_SET);

    /* Convert backslashes to forward slashes for server */
    strcpy(send_path, rel_path);
    p = send_path;
    while (*p) {
        if (*p == '\\') *p = '/';
        p++;
    }
    name_len = strlen(send_path);

    /* Send: cmd(1) + filename_len(1) + file_size(4) + filename + data */
    net_send_byte(CMD_PUSH);
    net_send_byte((unsigned char)name_len);
    net_send_u32(file_size);
    net_send(send_path, name_len);

    /* Send file data in chunks */
    remaining = file_size;
    while (remaining > 0) {
        chunk = remaining > FILE_BUF_SIZE ? FILE_BUF_SIZE : (int)remaining;
	read_bytes = fread(buf, 1, chunk, fp);
	net_send(buf, read_bytes);
	remaining -= read_bytes;
    }

    fclose(fp);

    printf("  Sent: %s (%lu bytes) ", rel_path, file_size);
    return read_ok_error();
}

/* Callback for push_all's file discovery */
static int push_count;
void push_all_cb(const char *rel_path, const char *full_path) {
    cmd_push_file(rel_path, full_path);
    push_count++;
}

void cmd_push(const char *args) {
    char filepath[MAX_PATH_LEN];
    char fullpath[MAX_PATH_LEN];

    if (!args || !args[0]) {
        printf("Usage: push <filename>\n");
        return;
    }

    strcpy(filepath, args);
    sprintf(fullpath, "%s\\%s", root_path, filepath);

    cmd_push_file(filepath, fullpath);
}

void cmd_push_all(void) {
    push_count = 0;
    printf("Scanning files...\n");
    find_files(root_path, "", push_all_cb);
    printf("Pushed %d files.\n", push_count);
}

void cmd_commit(const char *args) {
    int msg_len;

    if (!args || !args[0]) {
        printf("Usage: commit <message>\n");
        return;
    }

    msg_len = strlen(args);
    net_send_byte(CMD_COMMIT);
    net_send_u16((unsigned short)msg_len);
    net_send((void *)args, msg_len);

    read_ok_error();
}

void cmd_get(const char *args) {
    int name_len;

    if (!args || !args[0]) {
        printf("Usage: get <filename>\n");
        return;
    }

    name_len = strlen(args);
    net_send_byte(CMD_GET);
    net_send_byte((unsigned char)name_len);
    net_send((void *)args, name_len);

    read_file_data();
}

void cmd_pull(void) {
    int result;
    char msg[MAX_MESSAGE];
    unsigned char resp;
    unsigned short msg_len;
    int count, i;

    net_send_byte(CMD_PULL);

    /* First response: OK with count */
    if (net_recv_byte(&resp) < 0) return;
    if (resp == RESP_ERROR) {
        if (net_recv_u16(&msg_len) < 0) return;
        if (msg_len >= MAX_MESSAGE) msg_len = MAX_MESSAGE - 1;
        if (net_recv(msg, msg_len) < 0) return;
        msg[msg_len] = '\0';
        printf("  ERROR: %s\n", msg);
        return;
    }

		if (resp == RESP_OK) {
        if (net_recv_u16(&msg_len) < 0) return;
        if (msg_len >= MAX_MESSAGE) msg_len = MAX_MESSAGE - 1;
        if (net_recv(msg, msg_len) < 0) return;
        msg[msg_len] = '\0';
        printf("  %s\n", msg);

        /* Parse count from "Sending N files" */
        count = atoi(msg + 8); /* Skip "Sending " */
        for (i = 0; i < count; i++) {
            read_file_data();
        }
    }
}

void cmd_status(void) {
    net_send_byte(CMD_STATUS);
    read_file_list();
}

void cmd_list(void) {
    net_send_byte(CMD_LIST);
    read_file_list();
}

void cmd_git_push(void) {
    net_send_byte(CMD_GIT_PUSH);
    read_ok_error();
}

void cmd_git_pull(void) {
    net_send_byte(CMD_GIT_PULL);
    read_ok_error();
}

/* --- REPL --- */

void print_help(void) {
    printf("\nBowtie Commands:\n");
    printf("  push <file>       Send a single file\n");
    printf("  push_all          Send all non-ignored files\n");
    printf("  commit <msg>      Commit staged files\n");
    printf("  get <file>        Retrieve a single file\n");
    printf("  pull              Retrieve all tracked files\n");
    printf("  status            Show changed files on server\n");
		printf("  list              Show all tracked files\n");
    printf("  git_push          Push repo to remote\n");
    printf("  git_pull          Pull repo from remote\n");
    printf("  help              Show this help\n");
    printf("  quit              Disconnect and exit\n\n");
}

void run_repl(void) {
    char line[256];
    char *cmd;
    char *args;

    print_help();

    while (1) {
        printf("bowtie> ");
        if (!fgets(line, sizeof(line), stdin)) break;

        /* Strip newline */
        {
            int len = strlen(line);
            while (len > 0 && (line[len-1] == '\n' || line[len-1] == '\r'))
                line[--len] = '\0';
        }

        if (line[0] == '\0') continue;

        /* Split command and args */
        cmd = strtok(line, " ");
        args = strtok(NULL, "");

        if (stricmp(cmd, "quit") == 0 || stricmp(cmd, "exit") == 0) {
            break;
        } else if (stricmp(cmd, "help") == 0 || stricmp(cmd, "?") == 0) {
            print_help();
        } else if (stricmp(cmd, "push") == 0) {
            cmd_push(args);
        } else if (stricmp(cmd, "push_all") == 0) {
            cmd_push_all();
        } else if (stricmp(cmd, "commit") == 0) {
            cmd_commit(args);
        } else if (stricmp(cmd, "get") == 0) {
            cmd_get(args);
        } else if (stricmp(cmd, "pull") == 0) {
            cmd_pull();
				} else if (stricmp(cmd, "status") == 0) {
            cmd_status();
        } else if (stricmp(cmd, "list") == 0) {
            cmd_list();
        } else if (stricmp(cmd, "git_push") == 0 || stricmp(cmd, "gpush") == 0) {
            cmd_git_push();
        } else if (stricmp(cmd, "git_pull") == 0 || stricmp(cmd, "gpull") == 0) {
            cmd_git_pull();
        } else {
            printf("Unknown command: %s (type 'help')\n", cmd);
        }

        /* Keep TCP alive */
        tcp_tick(&sock);
    }
}

/* --- Main --- */

int main(int argc, char *argv[]) {
    longword host_ip;
    int name_len;

    printf("Bowtie v1.1 - Bow's Tie to the Outside World\n\n");

    /* Get root path (directory where bowtie.exe lives) */
    getcwd(root_path, MAX_PATH_LEN);

    /* Initialize defaults */
    server_host[0] = '\0';
    repo_name[0] = '\0';

    /* Load config file first */
    load_config();

    /* Command line args override config: bowtie [host] [repo] [port] */
    if (argc > 1) strcpy(server_host, argv[1]);
    if (argc > 2) strncpy(repo_name, argv[2], 31);
    if (argc > 3) server_port = (unsigned short)atoi(argv[3]);

    if (server_host[0] == '\0') {
        printf("No host configured.\n");
        printf("Set HOST in BOWTIE.CFG or run: bowtie <host> [repo] [port]\n");
        return 1;
    }

    if (repo_name[0] == '\0') {
        printf("No repo configured.\n");
        printf("Set REPO in BOWTIE.CFG or run: bowtie <host> <repo> [port]\n");
        return 1;
    }

    /* Initialize WATTCP */
    sock_init();

    /* Resolve host */
    host_ip = resolve(server_host);
    if (!host_ip) {
        printf("Can't resolve: %s\n", server_host);
        return 1;
    }

    /* Connect */
    printf("Connecting to %s:%u (repo: %s)...\n", server_host, server_port, repo_name);

    if (!tcp_open(&sock, 0, host_ip, server_port, NULL)) {
        printf("Can't open connection\n");
        return 1;
    }

    /* Wait for connection to establish */
    sock_wait_established(&sock, 10, NULL, NULL);

    /* Send repo name handshake */
    name_len = strlen(repo_name);
    net_send_byte((unsigned char)name_len);
    net_send(repo_name, name_len);

    /* Read server response */
    if (read_ok_error() != 1) {
        printf("Server rejected repo selection.\n");
        sock_close(&sock);
        return 1;
    }

    printf("Connected!\n");
    connected = 1;

    /* Load ignore rules */
    load_ignore();

    /* Run REPL */
    run_repl();

    /* Cleanup */
    sock_close(&sock);
    sock_wait_closed(&sock, 5, NULL, NULL);

    printf("Disconnected.\n");
    return 0;

sock_err:
    printf("Network error: %s\n", sockerr(&sock));
    return 1;
}
