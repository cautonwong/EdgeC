/* D-43：三表同源的被校验期望。测试对照运行期表，脚本对照文档。 */

#ifndef DCU_698_TABLE_COUNTS_H
#define DCU_698_TABLE_COUNTS_H

#define DCU_698_OBJECT_ROWS 155        /* dcu_698_object_count() */
#define DCU_698_ACL_OBJECTS 150        /* Class 20 对象列表项数 */
#define DCU_698_PARAM_OIS_COUNT 11     /* DCU_698_PARAM_OIS 的 OI 数 */
#define DCU_698_ACL_ENCODED_BYTES 7821 /* dcu_698_appconn_object_list() 实测 */
#define DCU_698_ACL_EXCLUDED_OIS(X) X(0x5008) X(0x5009) X(0x500A) X(0x500B) X(0x5011)

#endif /* DCU_698_TABLE_COUNTS_H */
