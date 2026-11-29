"""用固定的低差异序列组合参数。所有组合仍向当前优胜版本发起完整的换位赛。"""
import re


def radical_inverse(index, base):
    value = 0.0
    factor = 1.0
    while index:
        index, digit = divmod(index, base)
        factor /= base
        value += digit * factor
    return value


def tune(source, name, setting):
    _, phase, number = name.split('_')
    index = int(number)
    fields = (
        ('enemyWeight', (1.5, 2, 2.7, 3.5, 4.5, 6.0, 8.0)),
        ('loopOverhead', (4, 9, 14, 20, 27, 36, 50)),
        ('positionWeight', (0, 0.6, 1.2, 2.2, 3.3, 4.8, 6.5)),
        ('frontierThreshold', (0, 0.4, 0.8, 1.1, 1.4, 1.8, 2.2)),
    )
    for i, (field, options) in enumerate(fields):
        fraction = radical_inverse(index, (2, 3, 5, 7)[i])
        if phase == 'coarse':
            value = options[int(fraction * len(options))]
        elif phase == 'fine':
            current = float(re.search(r'double '+field+r' = ([\d.]+);', source)[1])
            spread = (1.6, 10, 1.3, 0.30)[i]
            value = round(max(0.1, current+(2*fraction-1)*spread), 3)
        else:
            raise ValueError(phase)
        source = setting(source, field, float(value))
    return source
