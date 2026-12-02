#define _GNU_SOURCE

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

struct download {
    char *filename;
    char *url;
    char *timeout;
};

static int open_requests(const char *filename)
{
    int fd = open(filename, O_RDONLY);
    if (fd == -1) {
        perror(filename);
        return 0;
    }

    /* The parent reads through stdin so each child can close its copy. */
    if (fd != STDIN_FILENO) {
        if (dup2(fd, STDIN_FILENO) == -1) {
            perror("dup2");
            close(fd);
            return 0;
        }
        close(fd);
    }
    return 1;
}

static int parse_request(char *line, ssize_t length, struct download *request)
{
    if (length > 0 && line[length - 1] == '\n') {
        line[--length] = '\0';
    }
    if (length > 0 && line[length - 1] == '\r') {
        line[length - 1] = '\0';
    }

    char *separator = strchr(line, ' ');
    if (separator == NULL || separator == line) {
        return 0;
    }
    *separator = '\0';
    request->filename = line;
    request->url = separator + 1;
    if (*request->url == '\0' || *request->url == ' ') {
        return 0;
    }

    separator = strchr(request->url, ' ');
    request->timeout = NULL;
    if (separator != NULL) {
        *separator = '\0';
        request->timeout = separator + 1;
        if (*request->timeout == '\0' || strchr(request->timeout, ' ') != NULL) {
            return 0;
        }
    }
    return 1;
}

static void run_curl(const struct download *request)
{
    char *args[8];
    size_t count = 0;

    args[count++] = "curl";
    if (request->timeout != NULL) {
        args[count++] = "-m";
        args[count++] = request->timeout;
    }
    args[count++] = "-o";
    args[count++] = request->filename;
    args[count++] = "-s";
    args[count++] = request->url;
    args[count] = NULL;

    execvp(args[0], args);
    perror("curl");
}

static int print_start(pid_t child, size_t line_number)
{
    char message[96];
    int length = snprintf(message, sizeof message,
                          "process %ld processing line #%zu\n",
                          (long)child, line_number);
    if (length < 0 || (size_t)length >= sizeof message) {
        return 0;
    }

    /* Make each start message visible even when stdout is redirected. */
    size_t offset = 0;
    while (offset < (size_t)length) {
        ssize_t written = write(STDOUT_FILENO, message + offset,
                                (size_t)length - offset);
        if (written <= 0) {
            return 0;
        }
        offset += (size_t)written;
    }
    return 1;
}

static int reap_child(void)
{
    if (wait(NULL) == -1) {
        perror("wait");
        return 0;
    }
    return 1;
}

static int process_downloads(long limit)
{
    char *line = NULL;
    size_t capacity = 0;
    size_t line_number = 0;
    long active = 0;
    int result = EXIT_SUCCESS;

    for (;;) {
        ssize_t length = getline(&line, &capacity, stdin);
        if (length == -1) {
            if (ferror(stdin)) {
                perror("getline");
                result = EXIT_FAILURE;
            }
            break;
        }

        struct download request;
        ++line_number;
        if (!parse_request(line, length, &request)) {
            fprintf(stderr, "Invalid download request on line %zu\n", line_number);
            result = EXIT_FAILURE;
            break;
        }

        /* Whichever child finishes first frees one slot. */
        if (active == limit) {
            if (!reap_child()) {
                result = EXIT_FAILURE;
                break;
            }
            --active;
        }

        pid_t child = fork();
        if (child == -1) {
            perror("fork");
            result = EXIT_FAILURE;
            break;
        }
        if (child == 0) {
            close(STDIN_FILENO);
            run_curl(&request);
            free(line);
            exit(EXIT_FAILURE);
        }

        ++active;
        if (!print_start(child, line_number)) {
            fprintf(stderr, "Could not print the start message\n");
            result = EXIT_FAILURE;
            break;
        }
    }

    free(line);
    if (fclose(stdin) == EOF) {
        perror("fclose");
        result = EXIT_FAILURE;
    }
    while (active > 0) {
        if (!reap_child()) {
            result = EXIT_FAILURE;
            break;
        }
        --active;
    }
    return result;
}

static long parse_process_limit(const char *text)
{
    char *end;
    long limit = strtol(text, &end, 10);
    if (end == text || *end != '\0' || limit < 1) {
        return 0;
    }

    /* Check the digits because strtol returns a capped value on overflow. */
    long remaining = limit;
    while (end > text && end[-1] >= '0' && end[-1] <= '9') {
        --end;
        if (*end - '0' != remaining % 10) {
            return 0;
        }
        remaining /= 10;
    }
    return remaining == 0 ? limit : 0;
}

int main(int argc, char *argv[])
{
    if (argc != 3) {
        fprintf(stderr, "Usage: %s <download-file> <max-processes>\n", argv[0]);
        return EXIT_FAILURE;
    }

    long limit = parse_process_limit(argv[2]);
    if (limit == 0) {
        fprintf(stderr, "Maximum processes must be a positive integer\n");
        return EXIT_FAILURE;
    }
    if (!open_requests(argv[1])) {
        return EXIT_FAILURE;
    }
    return process_downloads(limit);
}
