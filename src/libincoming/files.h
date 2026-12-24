/* File work: choosing output names, atomic writes, copy, move and folders. */
#ifndef INCOMING_FILES_H
#define INCOMING_FILES_H

#include "common.h"
#include "paths.h"

extern PathSet reserved_outputs;

int reserve_output_path(const char *desired, char *out, size_t out_size);
int temporary_output_path(const char *final_path, char *out, size_t out_size);
int commit_output(const char *temporary_path, char *final_path);
void discard_output(const char *temporary_path);
int converted_output_path(const char *directory, const char *name,
                          const char *new_extension, char *out, size_t out_size);
int mkdir_p(const char *path);
int copy_file(const char *source, char *destination);
int move_file(const char *source, const char *destination);
int write_dummy_file(const char *desired);
int list_directory(const char *directory, PathStack *names);
void remove_tree(const char *root);
void remove_empty_source_directories(const char *root);
int require_regular_file(const char *path, const char *purpose, struct stat *info);
int read_file(const char *path, char **contents);
void format_size(off_t size, char *out, size_t out_size);

#endif
