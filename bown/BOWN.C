/*
 * BOWN - "To make ready"
 *
 * Usage:
 *	bown <directory> <name> 	     - create .h & .cpp in <directory>
 *	bown header <directory> <name> - create just .h in <directory>
 *	bown class <directory> <name>  - explicit version of creating .h/.cpp
 */


#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dir.h>
#include <dos.h>
#include <ctype.h>

#define MAX_PATH_LEN (120)
#define MAX_NAME_LEN (32)

int mkdir_maybe(const char* path) {
	char tmp[MAX_PATH_LEN];
	char *p;
	int len;

	len = strlen(path);

	// sanity check
	if (len >= MAX_PATH_LEN) {
		return 0;
	}

	strcpy(tmp, path);
	tmp[MAX_PATH_LEN - 1] = '\0';

	// remove trailing backslash
	if (tmp[len - 1] == '\\') {
		tmp[len - 1] = '\0';
	}

	for (p = tmp + 1; *p; ++p) {
		if (*p == '\\') {
			*p = '\0';
			mkdir(tmp);
			*p = '\\';
		}
	}

	return mkdir(tmp);
}

int make_header_guard(const char* name, char* headerGuard, int size) {
	int i;
	int len = strlen(name);

	if (len + 4 >= size) {
		len = size - 5;
	}

	headerGuard[0] = '_';
	for (i = 0; i < len; ++i) {
		headerGuard[i + 1] = toupper(name[i]);
	}
	headerGuard[len + 1] = '_';
	headerGuard[len + 2] = 'H';
	headerGuard[len + 3] = '_';
	headerGuard[len + 4] = '\0';

	return 1;
}

int make_classname(const char* name, char* classname, int size) {
	int i;
	int len = strlen(name);

	if (len >= size) {
		len = size -1;
	}

	for (i = 0; i < len; ++i) {
		classname[i] = (i == 0) ? toupper(name[i]) : name[i];
	}

	classname[len] = '\0';
	return 1;
}

int write_header(const char* dir, const char* name, int isClass) {
	char upperName[MAX_NAME_LEN];
	char classname[MAX_NAME_LEN];
	char headerGuard[MAX_NAME_LEN + 8];
	char filepath[MAX_NAME_LEN];

	int i;
	FILE *fp;

	for (i = 0; name[i] && i < MAX_NAME_LEN; ++i) {
		upperName[i] = toupper(name[i]);
	}
	upperName[i] = '\0';

	sprintf(filepath, "%s\\%s.H", dir, upperName);
	make_header_guard(name, headerGuard, sizeof(headerGuard));

	fp = fopen(filepath, "w");
	if (fp == 0) {
		printf("\tError: unable to create file %s", filepath);
		return 0;
	}

	fprintf(fp, "#ifndef %s\n", headerGuard);
	fprintf(fp, "#define %s\n", headerGuard);
	fprintf(fp, "\n");

	if (isClass) {
		make_classname(name, classname, sizeof(classname));
		fprintf(fp, "class %s {\n", classname);
		fprintf(fp, "\n");
		fprintf(fp, "public:\n");
		fprintf(fp, "\t%s();\n", classname);
		fprintf(fp, "\tvirtual ~%s();\n", classname);
		fprintf(fp, "};\n");
	}

	fprintf(fp, "\n");
	fprintf(fp, "#endif\n");

	fclose(fp);
	printf("\tCreate Header: ", filepath);
  return 1;
}

int make_include_path(const char* path, const char* name, char* includepath) {
	sprintf(includepath, "%s\\%s.h", path, name);
	return 1;
}

int write_class(const char* dir, const char* name, int isClass) {
	char filepath[MAX_PATH_LEN];
	char upperName[MAX_NAME_LEN];
	char classname[MAX_NAME_LEN];
	char includepath[MAX_PATH_LEN];
	char lowerInclude[MAX_PATH_LEN];
	FILE *fp;
	int i;

	if (!isClass) {
		return 1; // not a failure
	}

	for (i = 0; name[i] && i < MAX_NAME_LEN - 1; ++i) {
		upperName[i] = toupper(name[i]);
	}
	upperName[i] = '\0';

	make_include_path(dir, name, includepath);
	for (i = 0; includepath[i]; ++i) {
		lowerInclude[i] = tolower(includepath[i]);
	}
	lowerInclude[i] = '\0';

	sprintf(filepath, "%s\\%s.CPP", dir, upperName);
	fp = fopen(filepath, "w");
	if (fp == 0) {
		printf("\tError: can't create %s", filepath);
		return 0;
	}

	make_classname(name, classname, sizeof(classname));
	fprintf(fp, "#include \"%s\"\n", lowerInclude);
	fprintf(fp, "\n");
	fprintf(fp, "%s::%s() {\n", classname, classname);
	fprintf(fp, "}\n");
	fprintf(fp, "\n");
	fprintf(fp, "%s::~%s() {\n", classname, classname);
	fprintf(fp, "}\n");

	fclose(fp);
	printf("\tCreated cpp file: %s", filepath);

	return 1;
}

int main(int argc, char *argv[]) {
	char *command;
	char *dir;
	char *name;
	int isClass;
	int argi;

	if (argc <  3) {
		return 1;
	}

	argi = 1;
	if (argc > 3) {
		command = argv[1];
		argi++;
	} else {
		command = "class";
	}

	dir = argv[argi++];
	name = argv[argi++];

	if (stricmp(command, "header") == 0) {
		isClass = 0;
	} else if (stricmp(command, "class") != 0) {
		printf("Unknown command type: %s\n", command);
		return 2;
	}

	strlwr(name);
	printf("BOWN: %s \"%s\" in \"%s\"", isClass ? "class" : "header", name, dir);

	// maybe create directory
	mkdir_maybe(dir);

	// create both files
	if (!write_header(dir, name, isClass)) {
		return 3;
	}

	if (!write_class(dir, name, isClass)) {
		return 4;
	}

	printf("\tOperation complete.\n");
	return 0;
}