/* MiniCC example: structs, loops, malloc/free, printf and COM1 output.
 * Compile in-guest with: cc HELLO.C -o HELLO.BIN
 * 100% original MIT code.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <minios.h>

struct Node {
    int value;
    struct Node *next;
};

static int list_sum(struct Node *head)
{
    int total = 0;
    while (head) {
        total += head->value;
        head = head->next;
    }
    return total;
}

int main(void)
{
    struct Node *head = NULL;
    struct Node *node;
    int i;
    int fib[12];
    int ok = 1;
    char line[64];
    const char *pass = "[minicc-hello] PASS\n";

    for (i = 0; i < 6; i++) {
        node = (struct Node *)malloc(sizeof(struct Node));
        if (!node) {
            ok = 0;
            break;
        }
        node->value = i * i + 1;
        node->next = head;
        head = node;
    }

    if (list_sum(head) != 61)
        ok = 0;

    while (head) {
        node = head;
        head = head->next;
        free(node);
    }

    fib[0] = 0;
    fib[1] = 1;
    for (i = 2; i < 12; i++)
        fib[i] = fib[i - 1] + fib[i - 2];
    if (fib[11] != 89)
        ok = 0;

    snprintf(line, sizeof(line), "hello fib=%d ok=%d\n", fib[11], ok);
    printf("%s", line);

    if (ok) {
        minios_serial_write(pass, (unsigned int)strlen(pass));
    } else {
        const char *fail = "[minicc-hello] FAIL\n";
        minios_serial_write(fail, (unsigned int)strlen(fail));
    }
    return ok ? 0 : 1;
}
